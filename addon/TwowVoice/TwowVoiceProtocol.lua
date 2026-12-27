-- TwowVoiceProtocol.lua
-- Strict Lua 5.0 codec for the TWV addon channel (Turtle WoW 1.18.1 build 7272).
--
-- Lua 5.0 rules enforced by tests/unit/lua/test_lua50_static.ps1:
--   table.getn, string.find, string.gfind, string.sub, string.len, string.lower,
--   table.insert, table.concat, pairs, pcall, math.floor, tonumber, tostring.
--   No length operator, no Lua 5.1 pattern helpers, no secure hooks, no ellipsis varargs.
--
-- Wire compatibility:
--   Prefix: TWV (wire frame is prefix + TAB + message, total <= 255 bytes).
--   Escaping matches modules/shared/include/TwowVoice/AddonFrameCodec.hpp:
--     backslash -> double backslash, pipe -> backslash p, newline -> backslash n.
--   Multipart chunk format matches the shared codec:
--     V1|C|<msgId>|<idx>/<total>|<raw slice>
--   Limits: <= 16 parts, <= 4096 reassembled bytes, 5 s reassembly TTL.
--
-- Client capability bits (HELLO capsMask, aligned with TwowVoice/VoiceProtocol.hpp):
--   1 proximity, 2 local TTS, 4 local STT, 8 spatial audio, 16 cloud opt-in,
--   32 native bridge b7272, 64 server offload, 128 spatial TTS, 256 speaking indicators.
--
-- Server -> client frames handled here:
--   V1|CAPS|<serverProto>|<hybrid|cloud|custom>|<policyFlags>|<catalogVersion>|<cloudOptInRequired>
--   V1|LINE|<msgId>|<speakerGuid>|<scope>|<voiceKey>|<lang>|<tsMs>|<expiryMs>|<flags>|<text>
--   V1|C|<msgId>|<idx>/<total>|<raw slice>
--   V1|CANCEL|<msgId|speakerGuid|scope:all>|<reason>
--   V1|CMD_ACK|<ackId>|<status>|<intent>|<detail>
--   V1|VOICE_MODE_ACK|<requested>|<effective>|<hideBotChatEff 0|1>|<revision>|<reason>
--   V1|STT_LANG_ACK|<effective primary|pair|auto>|<primary>|<secondary_or_none>|<allowAuto 0|1>
--   V1|PARTY_VOICE_ACK|<effective 0|1>|<default 0|1>
--   V1|SELF_VOICE_ACK|<effective 0|1>|<default 0|1>
--   V1|PROX_HUMAN_ACK|<effective 0|1>|<default 0|1>|<forcedGlobal 0|1>
--   V1|SPATIAL|<routeIdHex>|<distYd>|<bearingRad>
--   V1|SPATIAL_DROP|<routeIdHex>
--   V1|TALKER|<routeIdHex>|<guidHex>|<name>
--   V1|SPEAKING|<guidHex>|<active 0|1>|<ttlMs>|<name>
--   (V1|POLICY is accepted as an alias for V1|CAPS.)
--
-- Client -> server control builders (sent by UI only on explicit user action):
--   V1|HELLO|<minProto>|<maxProto>|<clientBuild>|<capsMask>
--   V1|CONSENT|<0|1>
--   V1|CMD_CONFIRM|<promptId>|<accept|decline>
--   V1|VOICE_MODE|<players|both|bots>|<hideBotChat 0|1>|<activeScope>|<revision>
--   V1|STT_LANG|<primary|pair|auto>
--   V1|PARTY_VOICE|<0|1>
--   V1|SELF_VOICE|<0|1>
--   V1|PROX_HUMAN|<0|1>
--   V1|PLAY_ACK|<msgId>|<start|done|fail>
--
-- Server policy flag bits (aligned with modules/shared/include/TwowVoice/AddonFrameCodec.hpp):
--   1     POLICY_LOCKED             server policy overrides client (mode authoritative)
--   2     POLICY_CLOUD_FALLBACK      cloud fallback allowed (always off by default)
--   4     POLICY_PROXIMITY_ENABLED   proximity voice enabled
--   8     POLICY_WORLD_CHAT_AUDIO    world chat audio enabled (default off)
--   16    POLICY_CLOUD_AUDIO_OPT_IN   account opted into cloud audio (server-recorded)
--   32    POLICY_VOICE_CMD_ENABLED   explicit voice command mode enabled
-- Extended bits (above the base server bit range 1..32):
--   64    POLICY_CLOUD_DISABLED      cloud audio disabled by server policy/cap
--   128   POLICY_TEXT_ONLY           server forces text-only fallback
--   256   POLICY_STT_DISABLED        speech-to-text disabled by server policy
--   512   POLICY_TTS_DISABLED        text-to-speech disabled by server policy
--   1024  POLICY_PROXIMITY_DISABLED  proximity audio disabled by server policy
--   2048  POLICY_MAINTENANCE         voice metadata paused for maintenance
--   4096  POLICY_SERVER_OFFLOAD      server-side STT/TTS offload enabled
--   8192  POLICY_STT_AUTO_ALL_CHANNELS  allow auto STT to send to all active chat channels (default off)
--   16384 POLICY_ALLOW_BOT_VOICE     allow bot-hear voice modes beyond players-only (0x4000; fail-closed)
--   32768 POLICY_HUMAN_VOICE_PROXIMITY  proximity/PTT human-voice-only option supported (0x8000)

TwowVoiceProtocol = {}
local P = TwowVoiceProtocol

P.PREFIX = "TWV"
P.ADDON_VERSION = "0.1.0"
P.PROTOCOL_MIN = 1
P.PROTOCOL_MAX = 1
P.CLIENT_BUILD = 7272

P.MAX_WIRE_BYTES = 255
P.MAX_FRAME_BYTES = 251
P.MAX_FIELDS = 32
P.MAX_MSGID_LEN = 32
P.MAX_VOICEKEY_LEN = 32
P.MAX_LANG_LEN = 16
P.MAX_CATALOG_LEN = 32
P.MAX_SPEAKER_GUID_LEN = 18
P.MAX_TEXT_BYTES = 1000
P.MAX_CANCEL_REASON_LEN = 64
P.MAX_ACK_ID_LEN = 32
P.MAX_INTENT_LEN = 32
P.MAX_ACK_DETAIL_LEN = 120
P.MAX_EXPIRY_MS = 60000
P.MAX_SPEAKING_TTL_MS = 30000
P.MAX_SPEAKER_NAME_LEN = 48
P.MAX_FLAGS = 65535
P.MAX_POLICY_FLAGS = 65535
P.MAX_MULTIPART_PARTS = 16
P.MAX_MULTIPART_BYTES = 4096
P.MULTIPART_TTL_SECONDS = 5
P.MULTIPART_SLICE_CHARS = 190
P.MAX_PENDING_MULTIPART = 32
P.DEDUP_TTL_SECONDS = 60
P.MAX_DEDUP_ENTRIES = 256
P.PROMPT_TTL_SECONDS = 15
P.MAX_VOICE_MODE_REVISION = 4294967295

P.CAP_PROXIMITY_OPUS = 1
P.CAP_LOCAL_TTS_POCKET = 2
P.CAP_LOCAL_STT_WHISPER = 4
P.CAP_SPATIAL_AUDIO = 8
P.CAP_CLOUD_AUDIO_OPT_IN = 16
P.CAP_CLOUD_AUDIO_OPTIN = 16
P.CAP_NATIVE_BRIDGE_B7272 = 32
P.CAP_SERVER_OFFLOAD = 64
P.CAP_SPATIAL_TTS = 128
P.CAP_SPEAKING_IND = 256

P.POLICY_LOCKED = 1
P.POLICY_CLOUD_FALLBACK = 2
P.POLICY_PROXIMITY_ENABLED = 4
P.POLICY_WORLD_CHAT_AUDIO = 8
P.POLICY_CLOUD_AUDIO_OPT_IN = 16
P.POLICY_VOICE_CMD_ENABLED = 32
-- Client-only extended bits (kept above server-defined range 1..32)
P.POLICY_CLOUD_DISABLED = 64
P.POLICY_TEXT_ONLY = 128
P.POLICY_STT_DISABLED = 256
P.POLICY_TTS_DISABLED = 512
P.POLICY_PROXIMITY_DISABLED = 1024
P.POLICY_MAINTENANCE = 2048
P.POLICY_SERVER_OFFLOAD = 4096
P.POLICY_STT_AUTO_ALL_CHANNELS = 8192
P.POLICY_ALLOW_BOT_VOICE = 16384
P.POLICY_HUMAN_VOICE_PROXIMITY = 32768

-- Voice line flags (mirrors modules/shared/include/TwowVoice/VoiceProtocol.hpp)
P.LINE_FLAG_SOUND_ONLY = 16
-- Server STT result flags: bit 4 marks a display-only transcript (Option 2 both)
P.STT_FLAG_DISPLAY_ONLY = 4

P.SCOPE_LIST = {
    "say", "yell", "party", "raid", "guild", "officer", "whisper", "npc_say", "npc_yell",
}

P.SCOPE_BY_CODE = {}
P.SCOPE_BY_CODE[0] = "say"
P.SCOPE_BY_CODE[1] = "yell"
P.SCOPE_BY_CODE[2] = "party"
P.SCOPE_BY_CODE[3] = "raid"
P.SCOPE_BY_CODE[4] = "guild"
P.SCOPE_BY_CODE[5] = "officer"
P.SCOPE_BY_CODE[6] = "whisper"
P.SCOPE_BY_CODE[7] = "npc_say"
P.SCOPE_BY_CODE[8] = "npc_yell"
P.SCOPE_BY_CODE[9] = "world"

P.SCOPE_NAMES = {
    say = true,
    yell = true,
    party = true,
    raid = true,
    guild = true,
    officer = true,
    whisper = true,
    npc_say = true,
    npc_yell = true,
    world = true,
}

P.PRESET_NAMES = {
    hybrid = true,
    cloud = true,
    custom = true,
}

P.VOICE_MODES = {
    players = true,
    both = true,
    bots = true,
}

P.STT_LANG_MODES = {
    primary = true,
    pair = true,
    auto = true,
}

P.PLAY_ACK_STATUS = {
    start = true,
    done = true,
    fail = true,
}

P.ACK_STATUS = {
    ok = true,
    rejected = true,
    denied = true,
    pending = true,
    confirm = true,
    pending_confirm = true,
    expired = true,
    cooldown = true,
    error = true,
}

P.callbacks = {}
P.clockFn = nil

local CALLBACK_NAMES = {
    "onCaps", "onLine", "onCancel", "onCmdAck", "onConfirmPrompt", "onPromptExpired",
    "onStateChange", "onTicketCap", "onSttResult", "onVoiceModeAck", "onVoicePrefsAck",
    "onSttLangAck", "onPartyVoiceAck", "onSelfVoiceAck", "onProxHumanAck", "onVoiceProfileAck", "onSpatial", "onSpatialDrop", "onTalker", "onSpeaking",
}

function P.NewState()
    return {
        capsReceived = false,
        protocolMismatch = false,
        serverProto = nil,
        effectivePreset = "hybrid",
        policyFlags = 0,
        voiceCatalogVersion = "",
        cloudOptInRequired = true,
        lastCapsAt = 0,
        lastLine = nil,
        lastAck = nil,
        lastVoiceModeAck = nil,
        lastVoicePrefsAck = nil,
        lastSttLangAck = nil,
        lastPartyVoiceAck = nil,
        lastSelfVoiceAck = nil,
        lastProxHumanAck = nil,
        pendingPrompt = nil,
        pending = {},
        dedup = {},
        stats = {
            received = 0,
            handled = 0,
            lines = 0,
            cancelled = 0,
            caps = 0,
            acks = 0,
            badFrame = 0,
            badVersion = 0,
            oversized = 0,
            badFormat = 0,
            duplicate = 0,
            expired = 0,
            unknownType = 0,
            multipartRejected = 0,
            multipartCompleted = 0,
            multipartExpired = 0,
            multipartDuplicate = 0,
            wrongChannel = 0,
            spoofedSender = 0,
            wrongPrefix = 0,
            callbackErrors = 0,
            protocolMismatch = 0,
            capsRequired = 0,
            langMismatch = 0,
            worldAudioDisabled = 0,
        },
    }
end

P.state = P.NewState()
P.preferredLanguage = "en"
-- Product default: world chat audio is off and requires explicit server POLICY_WORLD_CHAT_AUDIO (0x08).
P.worldChatAudio = false

function P.Reset()
    P.state = P.NewState()
    return true
end

function P.SetClock(fn)
    P.clockFn = fn
end

function P.Now()
    if P.clockFn then
        return P.clockFn()
    end
    if type(GetTime) == "function" then
        return GetTime()
    end
    return 0
end

local function bump(name, amount)
    local current = P.state.stats[name]
    if current == nil then current = 0 end
    P.state.stats[name] = current + (amount or 1)
end

local function trim(s)
    local _, _, out = string.find(s, "^%s*(.-)%s*$")
    return out or ""
end

local function countTable(t)
    local n = 0
    for _ in pairs(t) do
        n = n + 1
    end
    return n
end

local function invoke(name, a, b)
    local fn = P.callbacks[name]
    if type(fn) ~= "function" then
        return
    end
    local ok = pcall(fn, a, b)
    if not ok then
        bump("callbackErrors")
    end
end

function P.SetCallback(name, fn)
    for i = 1, table.getn(CALLBACK_NAMES) do
        if CALLBACK_NAMES[i] == name then
            P.callbacks[name] = fn
            return true
        end
    end
    return false
end

function P.SetCallbacks(tbl)
    if type(tbl) ~= "table" then
        return false
    end
    for i = 1, table.getn(CALLBACK_NAMES) do
        local name = CALLBACK_NAMES[i]
        if tbl[name] ~= nil then
            P.callbacks[name] = tbl[name]
        end
    end
    return true
end

function P.EscapeField(s)
    s = tostring(s or "")
    local out = {}
    local i = 1
    local len = string.len(s)
    while i <= len do
        local ch = string.sub(s, i, i)
        if ch == "\\" then
            table.insert(out, "\\\\")
        elseif ch == "|" then
            table.insert(out, "\\p")
        elseif ch == "\n" then
            table.insert(out, "\\n")
        elseif ch ~= "\r" then
            table.insert(out, ch)
        end
        i = i + 1
    end
    return table.concat(out)
end

function P.UnescapeField(s)
    s = tostring(s or "")
    local out = {}
    local i = 1
    local len = string.len(s)
    while i <= len do
        local ch = string.sub(s, i, i)
        if ch == "\\" and i < len then
            local nxt = string.sub(s, i + 1, i + 1)
            if nxt == "\\" then
                table.insert(out, "\\")
                i = i + 2
            elseif nxt == "p" then
                table.insert(out, "|")
                i = i + 2
            elseif nxt == "n" then
                table.insert(out, "\n")
                i = i + 2
            else
                table.insert(out, ch)
                i = i + 1
            end
        else
            table.insert(out, ch)
            i = i + 1
        end
    end
    return table.concat(out)
end

local function findUnescapedPipe(text, fromPos)
    local i = fromPos
    local len = string.len(text)
    while i <= len do
        local ch = string.sub(text, i, i)
        if ch == "\\" and i < len then
            i = i + 2
        elseif ch == "|" then
            return i
        else
            i = i + 1
        end
    end
    return nil
end

local function splitUnescapedPipe(text)
    local raw = {}
    local cur = ""
    local i = 1
    local len = string.len(text)
    while i <= len do
        local ch = string.sub(text, i, i)
        if ch == "\\" and i < len then
            cur = cur .. string.sub(text, i, i + 1)
            i = i + 2
        elseif ch == "|" then
            table.insert(raw, cur)
            if table.getn(raw) > P.MAX_FIELDS then
                return nil, 0
            end
            cur = ""
            i = i + 1
        else
            cur = cur .. ch
            i = i + 1
        end
    end
    table.insert(raw, cur)
    if table.getn(raw) > P.MAX_FIELDS then
        return nil, 0
    end
    local parts = {}
    for idx = 1, table.getn(raw) do
        parts[idx] = P.UnescapeField(raw[idx])
    end
    return parts, table.getn(parts)
end

local function hasControlChar(s)
    for _ in string.gfind(s, "%c") do
        return true
    end
    return false
end

function P.IsValidUtf8(s)
    if type(s) ~= "string" then
        return false
    end
    local i = 1
    local len = string.len(s)
    while i <= len do
        local b = string.byte(s, i)
        if b < 32 or b == 127 then
            return false
        elseif b < 128 then
            i = i + 1
        elseif b >= 194 and b <= 223 then
            if i + 1 > len then
                return false
            end
            local b2 = string.byte(s, i + 1)
            if b2 < 128 or b2 > 191 then
                return false
            end
            i = i + 2
        elseif b >= 224 and b <= 239 then
            if i + 2 > len then
                return false
            end
            local b2 = string.byte(s, i + 1)
            local b3 = string.byte(s, i + 2)
            if b3 < 128 or b3 > 191 then
                return false
            end
            if b == 224 then
                if b2 < 160 or b2 > 191 then
                    return false
                end
            elseif b == 237 then
                if b2 < 128 or b2 > 159 then
                    return false
                end
            elseif b2 < 128 or b2 > 191 then
                return false
            end
            i = i + 3
        elseif b >= 240 and b <= 244 then
            if i + 3 > len then
                return false
            end
            local b2 = string.byte(s, i + 1)
            local b3 = string.byte(s, i + 2)
            local b4 = string.byte(s, i + 3)
            if b3 < 128 or b3 > 191 or b4 < 128 or b4 > 191 then
                return false
            end
            if b == 240 then
                if b2 < 144 or b2 > 191 then
                    return false
                end
            elseif b == 244 then
                if b2 < 128 or b2 > 143 then
                    return false
                end
            elseif b2 < 128 or b2 > 191 then
                return false
            end
            i = i + 4
        else
            return false
        end
    end
    return true
end

local function isSafeToken(s, maxLen)
    if type(s) ~= "string" then
        return false
    end
    local len = string.len(s)
    if len == 0 or len > maxLen then
        return false
    end
    if not string.find(s, "^[%w_%-%._:]+$") then
        return false
    end
    return true
end

local function isSafeIntent(s)
    if type(s) ~= "string" then
        return false
    end
    local len = string.len(s)
    if len == 0 or len > P.MAX_INTENT_LEN then
        return false
    end
    if not string.find(s, "^[%w_%-]+$") then
        return false
    end
    return true
end

local function isSafeVoiceKey(s)
    if type(s) ~= "string" then
        return false
    end
    local len = string.len(s)
    if len == 0 or len > P.MAX_VOICEKEY_LEN then
        return false
    end
    if not string.find(s, "^[%w_%-%.]+:[%w_%-%.]+$") then
        return false
    end
    return true
end

local function isSafeLang(s)
    if type(s) ~= "string" then
        return false
    end
    local len = string.len(s)
    if len < 2 or len > P.MAX_LANG_LEN then
        return false
    end
    if not string.find(s, "^%a[%a%-]*$") then
        return false
    end
    return true
end

local function baseLanguage(s)
    local dash = string.find(s, "%-")
    if dash ~= nil then
        return string.sub(s, 1, dash - 1)
    end
    return s
end

function P.SetPreferredLanguage(lang)
    if not isSafeLang(lang) then
        return false
    end
    P.preferredLanguage = string.lower(lang)
    return true
end

function P.GetPreferredLanguage()
    return P.preferredLanguage or "en"
end

function P.IsLanguageSupported(lang)
    if not isSafeLang(lang) then
        return false
    end
    local lowerLang = string.lower(lang)
    -- Accept validated RFC 5646 private-use WoW fantasy language tags (x-orc, x-darnassian, etc.)
    if string.sub(lowerLang, 1, 2) == "x-" then
        return true
    end
    local preferred = string.lower(P.preferredLanguage or "en")
    if lowerLang == preferred then
        return true
    end
    if baseLanguage(lowerLang) == baseLanguage(preferred) then
        return true
    end
    return false
end

local function isSpeakerGuid(s)
    if type(s) ~= "string" then
        return false
    end
    local len = string.len(s)
    if len < 3 or len > P.MAX_SPEAKER_GUID_LEN then
        return false
    end
    if not string.find(s, "^0x%x+$") then
        return false
    end
    return true
end

local function parseUint(s, maxValue)
    if type(s) ~= "string" then
        return nil
    end
    local len = string.len(s)
    if len == 0 or len > 20 then
        return nil
    end
    if not string.find(s, "^%d+$") then
        return nil
    end
    local n = tonumber(s)
    if n == nil or n < 0 or n > maxValue then
        return nil
    end
    return n
end

local function parseTimestamp(s)
    if type(s) ~= "string" then
        return nil
    end
    local len = string.len(s)
    if len == 0 or len > 20 then
        return nil
    end
    if not string.find(s, "^%d+$") then
        return nil
    end
    local n = tonumber(s)
    if n == nil or n < 0 then
        return nil
    end
    return n
end

local function parseOptIn(s)
    if s == "1" or s == "true" or s == "TRUE" then
        return true
    end
    if s == "0" or s == "false" or s == "FALSE" then
        return false
    end
    return nil
end

local function isSafeVoiceModeToken(s)
    if type(s) ~= "string" then
        return false
    end
    return P.VOICE_MODES[s] == true
end

local function isSafeSttLangMode(s)
    if type(s) ~= "string" then
        return false
    end
    return P.STT_LANG_MODES[s] == true
end

local function isSafeSttLangToken(s)
    if type(s) ~= "string" then
        return false
    end
    local len = string.len(s)
    if len < 1 or len > 8 then
        return false
    end
    if not string.find(s, "^[a-z0-9_%-]+$") then
        return false
    end
    return true
end

local function isSafeRouteIdHex(s)
    if type(s) ~= "string" then
        return false
    end
    local len = string.len(s)
    if len == 0 or len > 18 then
        return false
    end
    local hexStart = 1
    local prefix = string.sub(s, 1, 2)
    if prefix == "0x" or prefix == "0X" then
        hexStart = 3
    end
    local hexPart = string.sub(s, hexStart)
    local hexLen = string.len(hexPart)
    if hexLen == 0 or hexLen > 16 then
        return false
    end
    if not string.find(hexPart, "^%x+$") then
        return false
    end
    if string.find(hexPart, "[^0]") == nil then
        return false
    end
    return true
end

local function normalizeRouteIdHex(r)
    if not isSafeRouteIdHex(r) then
        return nil
    end
    local s = string.lower(r)
    if string.sub(s, 1, 2) == "0x" then
        s = string.sub(s, 3)
    end
    local len = string.len(s)
    if len < 16 then
        s = string.rep("0", 16 - len) .. s
    end
    return s
end

local function normalizeGuidHex(g)
    if type(g) ~= "string" then
        return nil
    end
    local len = string.len(g)
    if len == 0 or len > 18 then
        return nil
    end
    local s = string.lower(g)
    if string.sub(s, 1, 2) == "0x" then
        s = string.sub(s, 3)
    end
    local hexLen = string.len(s)
    if hexLen == 0 or hexLen > 16 then
        return nil
    end
    if not string.find(s, "^%x+$") then
        return nil
    end
    local _, _, trimmed = string.find(s, "^0*(%x+)$")
    if trimmed == nil or trimmed == "" then
        return "0"
    end
    return trimmed
end

P.NormalizeRouteIdHex = normalizeRouteIdHex
P.NormalizeGuidHex = normalizeGuidHex

local function isSafeTalkerName(s, allowEmpty)
    if type(s) ~= "string" then
        return false
    end
    local len = string.len(s)
    if len == 0 then
        return allowEmpty == true
    end
    if len > P.MAX_SPEAKER_NAME_LEN then
        return false
    end
    if hasControlChar(s) then
        return false
    end
    if string.find(s, "[|~]") then
        return false
    end
    if trim(s) == "" then
        return false
    end
    return P.IsValidUtf8(s)
end

local function parseBoundedDecimal(s, minValue, maxValue)
    if type(s) ~= "string" then
        return nil
    end
    local len = string.len(s)
    if len == 0 or len > 24 then
        return nil
    end
    local startPos = 1
    if string.sub(s, 1, 1) == "-" then
        startPos = 2
    end
    if startPos > len then
        return nil
    end
    local body = string.sub(s, startPos)
    if not string.find(body, "^%d+$") and not string.find(body, "^%d+%.%d+$") then
        return nil
    end
    local n = tonumber(s)
    if n == nil or (n - n) ~= 0 then
        return nil
    end
    if n < minValue or n > maxValue then
        return nil
    end
    return n
end

function P.NormalizeScope(raw)
    if type(raw) ~= "string" then
        return nil
    end
    if string.find(raw, "^%d+$") then
        local code = tonumber(raw)
        if code == nil then
            return nil
        end
        return P.SCOPE_BY_CODE[code]
    end
    local name = string.lower(raw)
    if P.SCOPE_NAMES[name] then
        return name
    end
    return nil
end

local function isSafeSpokenText(s)
    if type(s) ~= "string" then
        return false
    end
    local len = string.len(s)
    if len == 0 or len > P.MAX_TEXT_BYTES then
        return false
    end
    if hasControlChar(s) then
        return false
    end
    if trim(s) == "" then
        return false
    end
    return P.IsValidUtf8(s)
end

local function isSafeAckDetail(s)
    if type(s) ~= "string" then
        return false
    end
    local len = string.len(s)
    if len > P.MAX_ACK_DETAIL_LEN then
        return false
    end
    if hasControlChar(s) then
        return false
    end
    if len > 0 and not P.IsValidUtf8(s) then
        return false
    end
    return true
end

local function pruneMultipart(now)
    local pending = P.state.pending
    local keys = {}
    for key in pairs(pending) do
        table.insert(keys, key)
    end
    for i = 1, table.getn(keys) do
        local key = keys[i]
        local buf = pending[key]
        if buf and (now - buf.timestamp) > P.MULTIPART_TTL_SECONDS then
            pending[key] = nil
            bump("multipartExpired")
        end
    end
end

local function pruneDedup(now)
    local dedup = P.state.dedup
    local keys = {}
    for key in pairs(dedup) do
        table.insert(keys, key)
    end
    for i = 1, table.getn(keys) do
        local key = keys[i]
        local seenAt = dedup[key]
        if seenAt ~= nil and (now - seenAt) > P.DEDUP_TTL_SECONDS then
            dedup[key] = nil
        end
    end
end

local function ensureDedupCapacity()
    local dedup = P.state.dedup
    while countTable(dedup) >= P.MAX_DEDUP_ENTRIES do
        local oldestKey = nil
        local oldestAt = nil
        for key in pairs(dedup) do
            local seenAt = dedup[key]
            if oldestAt == nil or seenAt < oldestAt then
                oldestAt = seenAt
                oldestKey = key
            end
        end
        if oldestKey == nil then
            break
        end
        dedup[oldestKey] = nil
    end
end

local function handleCaps(parts)
    if table.getn(parts) ~= 7 then
        bump("badFormat")
        return false, "bad_format"
    end
    local proto = parseUint(parts[3], 255)
    if proto == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    if proto < P.PROTOCOL_MIN or proto > P.PROTOCOL_MAX then
        P.state.capsReceived = false
        P.state.protocolMismatch = true
        -- Fail closed: clear any cached server policy so stale presets/flags cannot be used.
        P.state.serverProto = nil
        P.state.effectivePreset = "hybrid"
        P.state.policyFlags = 0
        P.state.voiceCatalogVersion = ""
        P.state.cloudOptInRequired = true
        P.state.lastCapsAt = 0
        P.state.lastVoiceModeAck = nil
        bump("protocolMismatch")
        invoke("onStateChange", "protocol_mismatch", nil)
        return false, "protocol_mismatch"
    end
    local preset = string.lower(parts[4] or "")
    if not P.PRESET_NAMES[preset] then
        bump("badFormat")
        return false, "bad_format"
    end
    local flags = parseUint(parts[5], P.MAX_POLICY_FLAGS)
    if flags == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    local catalog = parts[6]
    if not isSafeToken(catalog, P.MAX_CATALOG_LEN) then
        bump("badFormat")
        return false, "bad_format"
    end
    local optInRequired = parseOptIn(parts[7])
    if optInRequired == nil then
        bump("badFormat")
        return false, "bad_format"
    end

    local now = P.Now()
    local firstCaps = not P.state.capsReceived
    local presetChanged = (P.state.effectivePreset ~= preset)
    local flagsChanged = (P.state.policyFlags ~= flags)
    local catalogChanged = (P.state.voiceCatalogVersion ~= catalog)
    local optInChanged = (P.state.cloudOptInRequired ~= optInRequired)
    P.state.protocolMismatch = false
    P.state.capsReceived = true
    P.state.serverProto = proto
    P.state.effectivePreset = preset
    P.state.policyFlags = flags
    P.state.voiceCatalogVersion = catalog
    P.state.cloudOptInRequired = optInRequired
    P.state.lastCapsAt = now
    bump("caps")
    bump("handled")
    local snapshot = P.GetPolicySnapshot()
    if firstCaps or presetChanged or flagsChanged or catalogChanged or optInChanged then
        invoke("onCaps", snapshot, nil)
    end
    invoke("onStateChange", "caps", snapshot)
    return true, "caps"
end

local function handleLine(parts)
    if P.state.protocolMismatch then
        bump("protocolMismatch")
        return false, "protocol_mismatch"
    end
    if not P.state.capsReceived then
        bump("capsRequired")
        return false, "caps_required"
    end
    if table.getn(parts) ~= 11 then
        bump("badFormat")
        return false, "bad_format"
    end
    local msgId = parts[3]
    if not isSafeToken(msgId, P.MAX_MSGID_LEN) then
        bump("badFormat")
        return false, "bad_format"
    end
    local speakerGuid = parts[4]
    if not isSpeakerGuid(speakerGuid) then
        bump("badFormat")
        return false, "bad_format"
    end
    local scope = P.NormalizeScope(parts[5])
    if scope == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    -- Defense in depth: World chat audio is off by default. Drop World-scope
    -- lines unless the server CAPS frame explicitly enables policy bit 0x08.
    if scope == "world" and not P.HasPolicyFlag(P.POLICY_WORLD_CHAT_AUDIO) then
        bump("worldAudioDisabled")
        return false, "world_audio_disabled"
    end
    local voiceKey = parts[6]
    if not isSafeVoiceKey(voiceKey) then
        bump("badFormat")
        return false, "bad_format"
    end
    local lang = parts[7]
    if not isSafeLang(lang) then
        bump("badFormat")
        return false, "bad_format"
    end
    if not P.IsLanguageSupported(lang) then
        bump("langMismatch")
        return false, "lang_mismatch"
    end
    local tsMs = parseTimestamp(parts[8])
    if tsMs == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    local expiryMs = parseUint(parts[9], P.MAX_EXPIRY_MS)
    if expiryMs == nil or expiryMs < 1 then
        bump("badFormat")
        return false, "bad_format"
    end
    local flags = parseUint(parts[10], P.MAX_FLAGS)
    if flags == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    local text = parts[11]
    if not isSafeSpokenText(text) then
        bump("badFormat")
        return false, "bad_format"
    end

    local now = P.Now()
    pruneDedup(now)
    if P.state.dedup[msgId] ~= nil then
        bump("duplicate")
        return false, "duplicate"
    end
    ensureDedupCapacity()
    P.state.dedup[msgId] = now

    local line = {
        msgId = msgId,
        speakerGuid = speakerGuid,
        scope = scope,
        voiceKey = voiceKey,
        lang = lang,
        tsMs = tsMs,
        expiryMs = expiryMs,
        flags = flags,
        text = text,
        receivedAt = now,
        expiresAt = now + (expiryMs / 1000),
    }
    P.state.lastLine = line
    bump("lines")
    bump("handled")
    invoke("onLine", line, nil)
    invoke("onStateChange", "line", line)
    return true, "line"
end

local function parseCancelTarget(target)
    if type(target) ~= "string" then
        return nil, nil
    end
    local len = string.len(target)
    if len == 0 or len > 64 then
        return nil, nil
    end
    local s1, _, scopeName = string.find(target, "^([%a_]+):all$")
    if s1 then
        local normalized = P.NormalizeScope(scopeName)
        if normalized == nil then
            return nil, nil
        end
        return "scope", normalized
    end
    if string.find(target, ":all$") then
        return nil, nil
    end
    if string.find(target, "^0x") then
        if not isSpeakerGuid(target) then
            return nil, nil
        end
        return "guid", target
    end
    if isSafeToken(target, P.MAX_MSGID_LEN) then
        return "msgid", target
    end
    return nil, nil
end

local function cancelMatchesLine(line, targetType, targetValue)
    if line == nil then
        return false
    end
    if targetType == "msgid" then
        return line.msgId == targetValue
    elseif targetType == "guid" then
        return line.speakerGuid == targetValue
    elseif targetType == "scope" then
        return line.scope == targetValue
    end
    return false
end

local function handleCancel(parts)
    if P.state.protocolMismatch then
        bump("protocolMismatch")
        return false, "protocol_mismatch"
    end
    if not P.state.capsReceived then
        bump("capsRequired")
        return false, "caps_required"
    end
    if table.getn(parts) ~= 4 then
        bump("badFormat")
        return false, "bad_format"
    end
    local target = parts[3]
    local targetType, targetValue = parseCancelTarget(target)
    if targetType == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    local reason = parts[4]
    if type(reason) ~= "string" then
        bump("badFormat")
        return false, "bad_format"
    end
    local reasonLen = string.len(reason)
    if reasonLen == 0 or reasonLen > P.MAX_CANCEL_REASON_LEN then
        bump("badFormat")
        return false, "bad_format"
    end
    if not string.find(reason, "^[%w_%-_%.]+$") then
        bump("badFormat")
        return false, "bad_format"
    end

    if cancelMatchesLine(P.state.lastLine, targetType, targetValue) then
        P.state.lastLine = nil
    end
    bump("cancelled")
    bump("handled")
    invoke("onCancel", target, reason)
    invoke("onStateChange", "cancel", target)
    return true, "cancel"
end

local function handleCmdAck(parts)
    if P.state.protocolMismatch then
        bump("protocolMismatch")
        return false, "protocol_mismatch"
    end
    if not P.state.capsReceived then
        bump("capsRequired")
        return false, "caps_required"
    end
    local count = table.getn(parts)
    if count ~= 5 and count ~= 6 then
        bump("badFormat")
        return false, "bad_format"
    end
    local ackId = parts[3]
    if not isSafeToken(ackId, P.MAX_ACK_ID_LEN) then
        bump("badFormat")
        return false, "bad_format"
    end
    local status = string.lower(parts[4] or "")
    if not P.ACK_STATUS[status] then
        bump("badFormat")
        return false, "bad_format"
    end
    local intent = parts[5]
    if not isSafeIntent(intent) then
        bump("badFormat")
        return false, "bad_format"
    end
    local detail = ""
    if count == 6 then
        detail = parts[6] or ""
    end
    if not isSafeAckDetail(detail) then
        bump("badFormat")
        return false, "bad_format"
    end

    local now = P.Now()
    local ack = {
        ackId = ackId,
        status = status,
        intent = intent,
        detail = detail,
        receivedAt = now,
    }
    P.state.lastAck = ack
    bump("acks")
    bump("handled")

    if status == "confirm" or status == "pending_confirm" then
        local prompt = {
            promptId = ackId,
            intent = intent,
            detail = detail,
            receivedAt = now,
            expiresAt = now + P.PROMPT_TTL_SECONDS,
        }
        P.state.pendingPrompt = prompt
        invoke("onCmdAck", ack, nil)
        invoke("onConfirmPrompt", prompt, nil)
        invoke("onStateChange", "prompt", ack)
        return true, "prompt"
    end

    invoke("onCmdAck", ack, nil)
    invoke("onStateChange", "ack", ack)
    return true, "ack"
end

local function handleTicketCap(parts)
    -- V1|TCAP|<relayHost>|<relayPort>|<ticketHost>|<ticketPort>|<claimId>|<claimToken>
    if table.getn(parts) ~= 8 then
        bump("badFormat")
        return false, "bad_format"
    end
    local relayHost = parts[3]
    local relayPort = parseUint(parts[4], 65535)
    local ticketHost = parts[5]
    local ticketPort = parseUint(parts[6], 65535)
    local claimId = parts[7]
    local claimToken = parts[8]
    if not isSafeToken(relayHost, 128) or relayPort == nil or relayPort < 1 or
       not isSafeToken(ticketHost, 128) or ticketPort == nil or ticketPort < 1 or
       not isSafeToken(claimId, 64) or not isSafeToken(claimToken, 128) then
        bump("badFormat")
        return false, "bad_format"
    end
    local cap = {
        relayHost = relayHost,
        relayPort = relayPort,
        ticketHost = ticketHost,
        ticketPort = ticketPort,
        claimId = claimId,
        claimToken = claimToken,
    }
    P.state.lastTicketCap = cap
    bump("handled")
    invoke("onTicketCap", cap, nil)
    invoke("onStateChange", "tcap", cap)
    return true, "tcap"
end

local function handleServerStt(parts)
    -- V1|STT|<flags>|<lang>|<text>
    if table.getn(parts) ~= 5 then
        bump("badFormat")
        return false, "bad_format"
    end
    local flags = parseUint(parts[3], 255)
    local lang = parts[4]
    local text = parts[5]
    if flags == nil or not isSafeLang(lang) then
        bump("badFormat")
        return false, "bad_format"
    end
    local tainted = false
    local quotient = math.floor(flags / 8)
    if (quotient - math.floor(quotient / 2) * 2) == 1 then
        tainted = true
    end
    local displayOnly = false
    local displayQuotient = math.floor(flags / P.STT_FLAG_DISPLAY_ONLY)
    if (displayQuotient - math.floor(displayQuotient / 2) * 2) == 1 then
        displayOnly = true
    end
    if not tainted then
        if not isSafeSpokenText(text) then
            bump("badFormat")
            return false, "bad_format"
        end
    elseif text ~= "" and not isSafeSpokenText(text) then
        bump("badFormat")
        return false, "bad_format"
    end
    local stt = {
        valid = true,
        flags = flags,
        tainted = tainted,
        displayOnly = displayOnly,
        lang = lang,
        text = text,
    }
    bump("handled")
    invoke("onSttResult", stt, nil)
    invoke("onStateChange", "stt", stt)
    return true, "stt"
end

local function handleVoiceModeAck(parts)
    -- V1|VOICE_MODE_ACK|<requested>|<effective>|<hideBotChatEff 0|1>|<revision>|<reason>
    if P.state.protocolMismatch then
        bump("protocolMismatch")
        return false, "protocol_mismatch"
    end
    if not P.state.capsReceived then
        bump("capsRequired")
        return false, "caps_required"
    end
    if table.getn(parts) ~= 7 then
        bump("badFormat")
        return false, "bad_format"
    end
    local requested = parts[3]
    local effective = parts[4]
    if not isSafeVoiceModeToken(requested) or not isSafeVoiceModeToken(effective) then
        bump("badFormat")
        return false, "bad_format"
    end
    local hideRaw = parseUint(parts[5], 1)
    if hideRaw == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    local revision = parseUint(parts[6], P.MAX_VOICE_MODE_REVISION)
    if revision == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    local reason = parts[7]
    if type(reason) ~= "string" then
        bump("badFormat")
        return false, "bad_format"
    end
    local reasonLen = string.len(reason)
    if reasonLen == 0 or reasonLen > P.MAX_CANCEL_REASON_LEN then
        bump("badFormat")
        return false, "bad_format"
    end
    if not string.find(reason, "^[%w_%-_%.]+$") then
        bump("badFormat")
        return false, "bad_format"
    end
    local ack = {
        requested = requested,
        effective = effective,
        hideBotChat = (hideRaw == 1),
        hideBotChatEff = hideRaw,
        revision = revision,
        reason = reason,
        receivedAt = P.Now(),
    }
    P.state.lastVoiceModeAck = ack
    bump("handled")
    invoke("onVoiceModeAck", ack, nil)
    invoke("onStateChange", "voice_mode_ack", ack)
    return true, "voice_mode_ack"
end

local function handleVoicePrefsAck(parts)
    -- V1|VOICE_PREFS_ACK|<appMin>|<appMax>|<appHear>|<appPan>|<appParty>|
    --                    <defMin>|<defMax>|<defHear>|<defPan>|<defParty>|<capMax>
    if P.state.protocolMismatch then
        bump("protocolMismatch")
        return false, "protocol_mismatch"
    end
    if table.getn(parts) ~= 13 then
        bump("badFormat")
        return false, "bad_format"
    end
    local appMin = parseUint(parts[3], 100)
    local appMax = parseUint(parts[4], 100)
    local appHear = parseUint(parts[5], 100)
    local appPan = parseUint(parts[6], 1)
    local appParty = parseUint(parts[7], 1)
    local defMin = parseUint(parts[8], 100)
    local defMax = parseUint(parts[9], 100)
    local defHear = parseUint(parts[10], 100)
    local defPan = parseUint(parts[11], 1)
    local defParty = parseUint(parts[12], 1)
    local capMax = parseUint(parts[13], 100)
    if appMin == nil or appMax == nil or appHear == nil or appPan == nil or appParty == nil or
       defMin == nil or defMax == nil or defHear == nil or defPan == nil or defParty == nil or
       capMax == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    local ack = {
        minRange = appMin,
        maxRange = appMax,
        botsHearRadius = appHear,
        stereoPan = (appPan == 1),
        includeParty = (appParty == 1),
        defaultMinRange = defMin,
        defaultMaxRange = defMax,
        defaultBotsHearRadius = defHear,
        defaultStereoPan = (defPan == 1),
        defaultIncludeParty = (defParty == 1),
        capMaxRange = capMax,
        receivedAt = P.Now(),
    }
    P.state.lastVoicePrefsAck = ack
    bump("handled")
    invoke("onVoicePrefsAck", ack, nil)
    invoke("onStateChange", "voice_prefs_ack", ack)
    return true, "voice_prefs_ack"
end

local function handleSttLangAck(parts)
    -- V1|STT_LANG_ACK|<effective primary|pair|auto>|<primary>|<secondary_or_none>|<allowAuto 0|1>
    if P.state.protocolMismatch then
        bump("protocolMismatch")
        return false, "protocol_mismatch"
    end
    if table.getn(parts) ~= 6 then
        bump("badFormat")
        return false, "bad_format"
    end
    local effective = parts[3]
    if not isSafeSttLangMode(effective) then
        bump("badFormat")
        return false, "bad_format"
    end
    local primary = parts[4]
    local secondaryRaw = parts[5]
    if not isSafeSttLangToken(primary) or not isSafeSttLangToken(secondaryRaw) then
        bump("badFormat")
        return false, "bad_format"
    end
    local allowAutoRaw = parts[6]
    if allowAutoRaw ~= "0" and allowAutoRaw ~= "1" then
        bump("badFormat")
        return false, "bad_format"
    end
    local ack = {
        effective = effective,
        primary = primary,
        secondary = (secondaryRaw == "none" and "" or secondaryRaw),
        allowAuto = (allowAutoRaw == "1"),
        receivedAt = P.Now(),
    }
    P.state.lastSttLangAck = ack
    bump("handled")
    invoke("onSttLangAck", ack, nil)
    invoke("onStateChange", "stt_lang_ack", ack)
    return true, "stt_lang_ack"
end

local function handlePartyVoiceAck(parts)
    -- V1|PARTY_VOICE_ACK|<effective 0|1>|<default 0|1>
    if P.state.protocolMismatch then
        bump("protocolMismatch")
        return false, "protocol_mismatch"
    end
    if table.getn(parts) ~= 4 then
        bump("badFormat")
        return false, "bad_format"
    end
    local effRaw = parts[3]
    local defRaw = parts[4]
    if (effRaw ~= "0" and effRaw ~= "1") or (defRaw ~= "0" and defRaw ~= "1") then
        bump("badFormat")
        return false, "bad_format"
    end
    local ack = {
        enabled = (effRaw == "1"),
        defaultEnabled = (defRaw == "1"),
        receivedAt = P.Now(),
    }
    P.state.lastPartyVoiceAck = ack
    bump("handled")
    invoke("onPartyVoiceAck", ack, nil)
    invoke("onStateChange", "party_voice_ack", ack)
    return true, "party_voice_ack"
end

local function handleSelfVoiceAck(parts)
    -- V1|SELF_VOICE_ACK|<effective 0|1>|<default 0|1>
    if P.state.protocolMismatch then
        bump("protocolMismatch")
        return false, "protocol_mismatch"
    end
    if table.getn(parts) ~= 4 then
        bump("badFormat")
        return false, "bad_format"
    end
    local effRaw = parts[3]
    local defRaw = parts[4]
    if (effRaw ~= "0" and effRaw ~= "1") or (defRaw ~= "0" and defRaw ~= "1") then
        bump("badFormat")
        return false, "bad_format"
    end
    local ack = {
        enabled = (effRaw == "1"),
        defaultEnabled = (defRaw == "1"),
        receivedAt = P.Now(),
    }
    P.state.lastSelfVoiceAck = ack
    bump("handled")
    invoke("onSelfVoiceAck", ack, nil)
    invoke("onStateChange", "self_voice_ack", ack)
    return true, "self_voice_ack"
end

local function handleProxHumanAck(parts)
    -- V1|PROX_HUMAN_ACK|<effective 0|1>|<default 0|1>|<forcedGlobal 0|1>
    if P.state.protocolMismatch then
        bump("protocolMismatch")
        return false, "protocol_mismatch"
    end
    if table.getn(parts) ~= 5 then
        bump("badFormat")
        return false, "bad_format"
    end
    local effRaw = parts[3]
    local defRaw = parts[4]
    local forcedRaw = parts[5]
    if (effRaw ~= "0" and effRaw ~= "1") or (defRaw ~= "0" and defRaw ~= "1") or (forcedRaw ~= "0" and forcedRaw ~= "1") then
        bump("badFormat")
        return false, "bad_format"
    end
    local ack = {
        effective = (effRaw == "1"),
        defaultEnabled = (defRaw == "1"),
        forcedGlobal = (forcedRaw == "1"),
        receivedAt = P.Now(),
    }
    P.state.lastProxHumanAck = ack
    bump("handled")
    invoke("onProxHumanAck", ack, nil)
    invoke("onStateChange", "prox_human_ack", ack)
    return true, "prox_human_ack"
end

local function handleVoiceProfileAck(parts)
    -- V1|VOICE_PROFILE_ACK|<auto|vits:model_id:sid>
    if P.state.protocolMismatch then
        bump("protocolMismatch")
        return false, "protocol_mismatch"
    end
    if table.getn(parts) ~= 3 then
        bump("badFormat")
        return false, "bad_format"
    end
    local effective = string.lower(tostring(parts[3] or "auto"))
    if effective == "" then
        effective = "auto"
    end
    local ack = {
        effective = effective,
        receivedAt = P.Now(),
    }
    P.state.lastVoiceProfileAck = ack
    bump("handled")
    invoke("onVoiceProfileAck", ack, nil)
    invoke("onStateChange", "voice_profile_ack", ack)
    return true, "voice_profile_ack"
end

local function handleSpatial(parts)
    -- V1|SPATIAL|<routeIdHex>|<distYd>|<bearingRad>
    if P.state.protocolMismatch then
        bump("protocolMismatch")
        return false, "protocol_mismatch"
    end
    if not P.state.capsReceived then
        bump("capsRequired")
        return false, "caps_required"
    end
    if table.getn(parts) ~= 5 then
        bump("badFormat")
        return false, "bad_format"
    end
    local routeIdHex = parts[3]
    if not isSafeRouteIdHex(routeIdHex) then
        bump("badFormat")
        return false, "bad_format"
    end
    local dist = parseBoundedDecimal(parts[4], 0, 100)
    if dist == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    local bearing = parseBoundedDecimal(parts[5], -4, 4)
    if bearing == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    local spatial = {
        routeId = routeIdHex,
        routeIdHex = routeIdHex,
        dist = dist,
        bearing = bearing,
        receivedAt = P.Now(),
    }
    bump("handled")
    invoke("onSpatial", spatial, nil)
    return true, "spatial"
end

local function handleSpatialDrop(parts)
    -- V1|SPATIAL_DROP|<routeIdHex>
    if P.state.protocolMismatch then
        bump("protocolMismatch")
        return false, "protocol_mismatch"
    end
    if not P.state.capsReceived then
        bump("capsRequired")
        return false, "caps_required"
    end
    if table.getn(parts) ~= 3 then
        bump("badFormat")
        return false, "bad_format"
    end
    local routeIdHex = parts[3]
    if not isSafeRouteIdHex(routeIdHex) then
        bump("badFormat")
        return false, "bad_format"
    end
    bump("handled")
    invoke("onSpatialDrop", routeIdHex, nil)
    return true, "spatial_drop"
end

local function handleTalker(parts)
    -- V1|TALKER|<routeIdHex>|<guidHex>|<name>
    if P.state.protocolMismatch then
        bump("protocolMismatch")
        return false, "protocol_mismatch"
    end
    if not P.state.capsReceived then
        bump("capsRequired")
        return false, "caps_required"
    end
    if table.getn(parts) ~= 5 then
        bump("badFormat")
        return false, "bad_format"
    end
    local normRoute = normalizeRouteIdHex(parts[3])
    if normRoute == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    local normGuid = normalizeGuidHex(parts[4])
    if normGuid == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    local name = parts[5]
    if not isSafeTalkerName(name, false) then
        bump("badFormat")
        return false, "bad_format"
    end
    bump("handled")
    invoke("onTalker", {
        routeId = normRoute,
        guid = normGuid,
        name = name,
    }, nil)
    return true, "talker"
end

local function handleSpeaking(parts)
    -- V1|SPEAKING|<guidHex>|<active 0|1>|<ttlMs>|<name>
    if P.state.protocolMismatch then
        bump("protocolMismatch")
        return false, "protocol_mismatch"
    end
    if not P.state.capsReceived then
        bump("capsRequired")
        return false, "caps_required"
    end
    if table.getn(parts) ~= 6 then
        bump("badFormat")
        return false, "bad_format"
    end
    local normGuid = normalizeGuidHex(parts[3])
    if normGuid == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    local active = parseUint(parts[4], 1)
    if active == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    local ttlMs = parseUint(parts[5], P.MAX_SPEAKING_TTL_MS)
    if ttlMs == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    local name = parts[6]
    if not isSafeTalkerName(name, active == 0) then
        bump("badFormat")
        return false, "bad_format"
    end
    bump("handled")
    invoke("onSpeaking", {
        guid = normGuid,
        active = (active == 1),
        ttlMs = ttlMs,
        name = name,
    }, nil)
    return true, "speaking"
end

local function handleMultipart(message, p2, meta)
    if meta and meta.reassembled then
        bump("badFormat")
        return false, "nested_multipart"
    end
    local p3 = findUnescapedPipe(message, p2 + 1)
    if p3 == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    local p4 = findUnescapedPipe(message, p3 + 1)
    if p4 == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    local msgId = P.UnescapeField(string.sub(message, p2 + 1, p3 - 1))
    local partSpec = P.UnescapeField(string.sub(message, p3 + 1, p4 - 1))
    local slice = string.sub(message, p4 + 1)
    if not isSafeToken(msgId, P.MAX_MSGID_LEN) then
        bump("badFormat")
        return false, "bad_format"
    end
    if string.len(slice) == 0 then
        bump("badFormat")
        return false, "bad_format"
    end
    local _, _, idxStr, totalStr = string.find(partSpec, "^(%d+)/(%d+)$")
    if idxStr == nil or totalStr == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    local idx = tonumber(idxStr)
    local total = tonumber(totalStr)
    if idx == nil or total == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    if total < 1 or total > P.MAX_MULTIPART_PARTS then
        bump("multipartRejected")
        return false, "too_many_parts"
    end
    if idx < 1 or idx > total then
        bump("multipartRejected")
        return false, "bad_part_index"
    end

    local now = P.Now()
    pruneMultipart(now)
    local pending = P.state.pending
    local senderKey = tostring((meta and meta.sender) or "") .. "|" .. tostring((meta and meta.channel) or "") .. "|" .. msgId
    local buf = pending[senderKey]
    if buf then
        if buf.partCount ~= total then
            pending[senderKey] = nil
            bump("multipartRejected")
            return false, "inconsistent_total"
        end
        if buf.parts[idx] ~= nil then
            bump("multipartDuplicate")
            return false, "duplicate_part"
        end
        if buf.totalBytes + string.len(slice) > P.MAX_MULTIPART_BYTES then
            pending[senderKey] = nil
            bump("multipartRejected")
            return false, "too_many_bytes"
        end
    else
        if countTable(pending) >= P.MAX_PENDING_MULTIPART then
            pruneMultipart(now)
            if countTable(pending) >= P.MAX_PENDING_MULTIPART then
                bump("multipartRejected")
                return false, "pending_limit"
            end
        end
        buf = {
            partCount = total,
            parts = {},
            receivedCount = 0,
            totalBytes = 0,
            timestamp = now,
            createdAt = now,
        }
        pending[senderKey] = buf
    end

    buf.parts[idx] = slice
    buf.receivedCount = buf.receivedCount + 1
    buf.totalBytes = buf.totalBytes + string.len(slice)

    if buf.receivedCount < buf.partCount then
        bump("handled")
        return true, "buffered"
    end

    local pieces = {}
    for i = 1, buf.partCount do
        pieces[i] = buf.parts[i] or ""
    end
    local assembled = table.concat(pieces)
    pending[senderKey] = nil
    if string.len(assembled) > P.MAX_MULTIPART_BYTES then
        bump("multipartRejected")
        return false, "too_many_bytes"
    end
    bump("multipartCompleted")
    local innerMeta = {
        channel = meta and meta.channel or nil,
        sender = meta and meta.sender or nil,
        reassembled = true,
    }
    return P.HandleFrame(assembled, innerMeta, true)
end

local function dispatchFrame(message, meta, reassembled)
    if type(message) ~= "string" then
        bump("badFrame")
        return false, "bad_frame"
    end
    local len = string.len(message)
    if len == 0 then
        bump("badFormat")
        return false, "bad_format"
    end
    -- Workaround: ClassicAPI.dll / Turtle WoW 1.18.1 doubles `|T` -> `||T`
    -- (inline texture escape guard) anywhere in addon strings, corrupting
    -- `V1|TCAP`, `V1|TALKER`, and names starting with `T` (e.g. `|Teresa Palin`).
    if string.find(message, "||[Tt]") then
        message = (string.gsub(message, "||([Tt])", "|%1"))
        len = string.len(message)
    end
    if reassembled then
        if len > P.MAX_MULTIPART_BYTES then
            bump("oversized")
            return false, "oversized"
        end
    elseif len > P.MAX_FRAME_BYTES then
        bump("oversized")
        return false, "oversized"
    end

    local p1 = findUnescapedPipe(message, 1)
    if p1 == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    local version = P.UnescapeField(string.sub(message, 1, p1 - 1))
    if version ~= "V1" then
        if string.find(version, "^V%d+$") then
            bump("badVersion")
            return false, "bad_version"
        end
        bump("badFormat")
        return false, "bad_format"
    end
    local p2 = findUnescapedPipe(message, p1 + 1)
    if p2 == nil then
        bump("badFormat")
        return false, "bad_format"
    end
    local msgType = P.UnescapeField(string.sub(message, p1 + 1, p2 - 1))
    if msgType == "C" then
        local mpMeta = {
            channel = meta and meta.channel or nil,
            sender = meta and meta.sender or nil,
            reassembled = reassembled,
        }
        return handleMultipart(message, p2, mpMeta)
    end

    local parts, count = splitUnescapedPipe(message)
    if parts == nil or count < 2 then
        bump("badFormat")
        return false, "bad_format"
    end
    if parts[1] ~= "V1" or parts[2] ~= msgType then
        bump("badFormat")
        return false, "bad_format"
    end
    if msgType == "CAPS" or msgType == "POLICY" then
        return handleCaps(parts)
    elseif msgType == "LINE" then
        return handleLine(parts)
    elseif msgType == "CANCEL" then
        return handleCancel(parts)
    elseif msgType == "CMD_ACK" then
        return handleCmdAck(parts)
    elseif msgType == "TCAP" then
        return handleTicketCap(parts)
    elseif msgType == "STT" then
        return handleServerStt(parts)
    elseif msgType == "VOICE_MODE_ACK" then
        return handleVoiceModeAck(parts)
    elseif msgType == "VOICE_PREFS_ACK" then
        return handleVoicePrefsAck(parts)
    elseif msgType == "STT_LANG_ACK" then
        return handleSttLangAck(parts)
    elseif msgType == "PARTY_VOICE_ACK" then
        return handlePartyVoiceAck(parts)
    elseif msgType == "SELF_VOICE_ACK" then
        return handleSelfVoiceAck(parts)
    elseif msgType == "PROX_HUMAN_ACK" then
        return handleProxHumanAck(parts)
    elseif msgType == "VOICE_PROFILE_ACK" then
        return handleVoiceProfileAck(parts)
    elseif msgType == "SPATIAL" then
        return handleSpatial(parts)
    elseif msgType == "SPATIAL_DROP" then
        return handleSpatialDrop(parts)
    elseif msgType == "TALKER" then
        return handleTalker(parts)
    elseif msgType == "SPEAKING" then
        return handleSpeaking(parts)
    end
    bump("unknownType")
    return false, "unknown_type"
end

function P.HandleFrame(message, meta, reassembled)
    if reassembled then
        return dispatchFrame(message, meta, true)
    end
    bump("received")
    return dispatchFrame(message, meta, false)
end

function P.HandleAddonMessage(prefix, message, channel, sender, playerName)
    if prefix ~= P.PREFIX then
        bump("wrongPrefix")
        return false, "wrong_prefix"
    end
    if type(message) ~= "string" then
        bump("badFrame")
        return false, "bad_frame"
    end
    if channel ~= nil and channel ~= "GUILD" then
        bump("wrongChannel")
        return false, "wrong_channel"
    end
    local selfName = playerName
    if selfName == nil and type(UnitName) == "function" then
        local ok, name = pcall(UnitName, "player")
        if ok then
            selfName = name
        end
    end
    if selfName ~= nil and selfName ~= "" and selfName ~= "Unknown" and sender ~= nil and sender ~= selfName then
        bump("spoofedSender")
        return false, "spoofed_sender"
    end
    if string.len(prefix) + 1 + string.len(message) > P.MAX_WIRE_BYTES then
        bump("oversized")
        return false, "oversized"
    end
    return P.HandleFrame(message, { channel = channel, sender = sender }, false)
end

function P.GetPendingPrompt()
    local prompt = P.state.pendingPrompt
    if prompt == nil then
        return nil
    end
    local now = P.Now()
    if now > prompt.expiresAt then
        P.state.pendingPrompt = nil
        invoke("onPromptExpired", prompt.promptId, prompt.intent)
        return nil
    end
    return prompt
end

function P.ClearPendingPrompt()
    P.state.pendingPrompt = nil
end

function P.Tick()
    local now = P.Now()
    pruneMultipart(now)
    pruneDedup(now)
    local prompt = P.state.pendingPrompt
    if prompt ~= nil and now > prompt.expiresAt then
        P.state.pendingPrompt = nil
        invoke("onPromptExpired", prompt.promptId, prompt.intent)
        invoke("onStateChange", "prompt_expired", prompt.promptId)
    end
    return true
end

function P.IsLineExpired(line)
    if line == nil then
        return true
    end
    return P.Now() > line.expiresAt
end

function P.HasPolicyFlag(flag)
    if not P.state.capsReceived then
        return false
    end
    if type(flag) ~= "number" or flag <= 0 then
        return false
    end
    local value = P.state.policyFlags
    if value < flag then
        return false
    end
    local quotient = math.floor(value / flag)
    local remainder = quotient - math.floor(quotient / 2) * 2
    return remainder == 1
end

function P.IsPolicyLocked()
    return P.HasPolicyFlag(P.POLICY_LOCKED)
end

function P.IsWorldChatAudioEnabled()
    return P.HasPolicyFlag(P.POLICY_WORLD_CHAT_AUDIO)
end

function P.IsBotVoiceAllowedByServer()
    return P.HasPolicyFlag(P.POLICY_ALLOW_BOT_VOICE)
end

function P.IsHumanVoiceProximitySupported()
    return P.HasPolicyFlag(P.POLICY_HUMAN_VOICE_PROXIMITY)
end

function P.IsSttAutoAllChannelsEnabled()
    return P.HasPolicyFlag(P.POLICY_STT_AUTO_ALL_CHANNELS)
end

function P.IsPolicyTextOnly()
    if not P.state.capsReceived then
        return false
    end
    if P.HasPolicyFlag(P.POLICY_TEXT_ONLY) or P.HasPolicyFlag(P.POLICY_MAINTENANCE) then
        return true
    end
    if P.HasPolicyFlag(P.POLICY_STT_DISABLED) and P.HasPolicyFlag(P.POLICY_TTS_DISABLED) then
        return true
    end
    return false
end

function P.GetPolicySnapshot()
    local s = P.state
    return {
        capsReceived = s.capsReceived,
        protocolMismatch = s.protocolMismatch,
        serverProto = s.serverProto,
        effectivePreset = s.effectivePreset,
        policyFlags = s.policyFlags,
        voiceCatalogVersion = s.voiceCatalogVersion,
        cloudOptInRequired = s.cloudOptInRequired,
        lastCapsAt = s.lastCapsAt,
        locked = P.IsPolicyLocked(),
        policyTextOnly = P.IsPolicyTextOnly(),
        worldChatAudioEnabled = P.IsWorldChatAudioEnabled(),
        sttAutoAllChannelsEnabled = P.IsSttAutoAllChannelsEnabled(),
        allowBotVoice = P.IsBotVoiceAllowedByServer(),
        humanVoiceProximitySupported = P.IsHumanVoiceProximitySupported(),
    }
end

function P.GetStatsSnapshot()
    local src = P.state.stats
    local out = {}
    for key in pairs(src) do
        out[key] = src[key]
    end
    return out
end

function P.GetPendingMultipartCount()
    return countTable(P.state.pending)
end

function P.GetDedupCount()
    return countTable(P.state.dedup)
end

function P.ValidateOutboundFrame(frame)
    if type(frame) ~= "string" then
        return false, "bad_frame"
    end
    local len = string.len(frame)
    if len == 0 or len > P.MAX_FRAME_BYTES then
        return false, "oversized"
    end
    if hasControlChar(frame) then
        return false, "control_char"
    end
    if not P.IsValidUtf8(frame) then
        return false, "bad_utf8"
    end
    return true, "ok"
end

function P.BuildHello(capsMask)
    local caps = tonumber(capsMask)
    if caps == nil or caps < 0 then
        caps = 0
    end
    if caps > P.MAX_FLAGS then
        caps = P.MAX_FLAGS
    end
    caps = math.floor(caps)
    local frame = "V1|HELLO|" .. P.PROTOCOL_MIN .. "|" .. P.PROTOCOL_MAX .. "|" .. P.CLIENT_BUILD .. "|" .. caps
    local ok = P.ValidateOutboundFrame(frame)
    if not ok then
        return nil
    end
    return frame
end

function P.BuildConsent(optedIn)
    local flag = "0"
    if optedIn then
        flag = "1"
    end
    return "V1|CONSENT|" .. flag
end

function P.BuildCommandConfirm(promptId, accepted)
    if not isSafeToken(promptId, P.MAX_ACK_ID_LEN) then
        return nil
    end
    local verdict = "decline"
    if accepted then
        verdict = "accept"
    end
    local frame = "V1|CMD_CONFIRM|" .. P.EscapeField(promptId) .. "|" .. verdict
    local ok = P.ValidateOutboundFrame(frame)
    if not ok then
        return nil
    end
    return frame
end

function P.BuildMultipartFrames(msgId, payload)
    if not isSafeToken(msgId, P.MAX_MSGID_LEN) then
        return nil, "bad_msgid"
    end
    if type(payload) ~= "string" then
        return nil, "bad_payload"
    end
    local len = string.len(payload)
    if len == 0 then
        return nil, "empty_payload"
    end
    if len > P.MAX_MULTIPART_BYTES then
        return nil, "too_many_bytes"
    end
    local total = math.floor((len + P.MULTIPART_SLICE_CHARS - 1) / P.MULTIPART_SLICE_CHARS)
    if total < 1 then
        total = 1
    end
    if total > P.MAX_MULTIPART_PARTS then
        return nil, "too_many_parts"
    end
    local frames = {}
    local escapedId = P.EscapeField(msgId)
    for idx = 1, total do
        local startPos = (idx - 1) * P.MULTIPART_SLICE_CHARS + 1
        local endPos = idx * P.MULTIPART_SLICE_CHARS
        local slice = string.sub(payload, startPos, endPos)
        local frame = "V1|C|" .. escapedId .. "|" .. idx .. "/" .. total .. "|" .. slice
        if string.len(frame) > P.MAX_FRAME_BYTES then
            return nil, "frame_too_large"
        end
        table.insert(frames, frame)
    end
    return frames, "ok"
end

function P.BuildVoiceMode(mode, hideBotChat, activeScope, revision)
    if not isSafeVoiceModeToken(mode) then
        return nil
    end
    local scope = P.NormalizeScope(activeScope or "say")
    if scope == nil then
        return nil
    end
    local hideFlag = "0"
    if hideBotChat == true or hideBotChat == 1 then
        hideFlag = "1"
    end
    local rev = tonumber(revision)
    if rev == nil or (rev - rev) ~= 0 or rev < 0 then
        rev = 0
    end
    if rev > P.MAX_VOICE_MODE_REVISION then
        rev = P.MAX_VOICE_MODE_REVISION
    end
    rev = math.floor(rev)
    local frame = "V1|VOICE_MODE|" .. mode .. "|" .. hideFlag .. "|" .. P.EscapeField(scope) .. "|" .. rev
    local ok = P.ValidateOutboundFrame(frame)
    if not ok then
        return nil
    end
    return frame
end

function P.SendVoiceMode(mode, hideBotChat, activeScope, revision)
    local frame = P.BuildVoiceMode(mode, hideBotChat, activeScope, revision)
    if frame == nil then
        return false, "build_failed"
    end
    return P.SendFrame(frame)
end

function P.BuildVoicePrefs(minRange, maxRange, botsHearRadius, stereoPan, includeParty)
    local maxYd = tonumber(maxRange)
    local minYd = tonumber(minRange)
    local hearYd = tonumber(botsHearRadius)
    if maxYd == nil or minYd == nil or hearYd == nil then
        return nil
    end
    maxYd = math.floor(maxYd + 0.5)
    minYd = math.floor(minYd + 0.5)
    hearYd = math.floor(hearYd + 0.5)
    if maxYd < 8 then maxYd = 8 elseif maxYd > 100 then maxYd = 100 end
    if minYd < 1 then minYd = 1 elseif minYd > maxYd then minYd = maxYd end
    if hearYd < 1 then hearYd = 1 elseif hearYd > 100 then hearYd = 100 end
    local panFlag = (stereoPan == true or stereoPan == 1) and "1" or "0"
    local partyFlag = (includeParty == true or includeParty == 1) and "1" or "0"
    local frame = "V1|VOICE_PREFS|" .. minYd .. "|" .. maxYd .. "|" .. hearYd .. "|" .. panFlag .. "|" .. partyFlag
    if not P.ValidateOutboundFrame(frame) then
        return nil
    end
    return frame
end

function P.SendVoicePrefs(minRange, maxRange, botsHearRadius, stereoPan, includeParty)
    local frame = P.BuildVoicePrefs(minRange, maxRange, botsHearRadius, stereoPan, includeParty)
    if frame == nil then
        return false, "build_failed"
    end
    return P.SendFrame(frame)
end

function P.SendVoicePrefsReset()
    local frame = "V1|VOICE_PREFS|default"
    if not P.ValidateOutboundFrame(frame) then
        return false, "build_failed"
    end
    return P.SendFrame(frame)
end

function P.BuildSttLang(mode)
    if not isSafeSttLangMode(mode) then
        return nil
    end
    local frame = "V1|STT_LANG|" .. mode
    if not P.ValidateOutboundFrame(frame) then
        return nil
    end
    return frame
end

function P.SendSttLang(mode)
    local frame = P.BuildSttLang(mode)
    if frame == nil then
        return false, "build_failed"
    end
    return P.SendFrame(frame)
end

function P.BuildPartyVoice(enabled)
    local flag = (enabled == true or enabled == 1) and "1" or "0"
    local frame = "V1|PARTY_VOICE|" .. flag
    if not P.ValidateOutboundFrame(frame) then
        return nil
    end
    return frame
end

function P.SendPartyVoice(enabled)
    local frame = P.BuildPartyVoice(enabled)
    if frame == nil then
        return false, "build_failed"
    end
    return P.SendFrame(frame)
end

function P.BuildSelfVoice(enabled)
    local flag = (enabled == true or enabled == 1) and "1" or "0"
    local frame = "V1|SELF_VOICE|" .. flag
    if not P.ValidateOutboundFrame(frame) then
        return nil
    end
    return frame
end

function P.SendSelfVoice(enabled)
    local frame = P.BuildSelfVoice(enabled)
    if frame == nil then
        return false, "build_failed"
    end
    return P.SendFrame(frame)
end

function P.BuildProxHuman(enabled)
    local flag = (enabled == true or enabled == 1) and "1" or "0"
    local frame = "V1|PROX_HUMAN|" .. flag
    if not P.ValidateOutboundFrame(frame) then
        return nil
    end
    return frame
end

function P.SendProxHuman(enabled)
    local frame = P.BuildProxHuman(enabled)
    if frame == nil then
        return false, "build_failed"
    end
    return P.SendFrame(frame)
end

function P.BuildVoiceProfile(key)
    local token = string.lower(tostring(key or "auto"))
    if token == "" then
        token = "auto"
    end
    if string.len(token) > 64 then
        return nil
    end
    if string.find(token, "[^a-z0-9_%-:]") ~= nil then
        return nil
    end
    local frame = "V1|VOICE_PROFILE|" .. token
    if not P.ValidateOutboundFrame(frame) then
        return nil
    end
    return frame
end

function P.SendVoiceProfile(key)
    local frame = P.BuildVoiceProfile(key)
    if frame == nil then
        return false, "build_failed"
    end
    return P.SendFrame(frame)
end

function P.BuildPlayAck(msgId, status)
    if not isSafeToken(msgId, P.MAX_MSGID_LEN) then
        return nil
    end
    if type(status) ~= "string" or not P.PLAY_ACK_STATUS[status] then
        return nil
    end
    local frame = "V1|PLAY_ACK|" .. P.EscapeField(msgId) .. "|" .. status
    local ok = P.ValidateOutboundFrame(frame)
    if not ok then
        return nil
    end
    return frame
end

function P.SendPlayAck(msgId, status)
    local frame = P.BuildPlayAck(msgId, status)
    if frame == nil then
        return false, "build_failed"
    end
    return P.SendFrame(frame)
end

P.transport = nil

function P.SetTransport(fn)
    P.transport = fn
end

function P.DefaultTransport(frame)
    if type(SendChatMessage) ~= "function" then
        return false, "no_chat_api"
    end
    local ok = P.ValidateOutboundFrame(frame)
    if not ok then
        return false, "bad_frame"
    end
    local line = ".vtwv " .. frame
    if string.len(line) > 255 then
        return false, "too_long_for_say"
    end
    SendChatMessage(line, "SAY")
    return true, "sent"
end

function P.SendFrame(frame)
    local ok = P.ValidateOutboundFrame(frame)
    if not ok then
        return false, "bad_frame"
    end
    local transport = P.transport
    if type(transport) ~= "function" then
        transport = P.DefaultTransport
    end
    local callOk, sentOk, reason = pcall(transport, frame)
    if not callOk then
        return false, "transport_error"
    end
    if sentOk == false then
        return false, tostring(reason or "send_failed")
    end
    return true, "sent"
end

function P.SendHello(capsMask)
    local frame = P.BuildHello(capsMask)
    if frame == nil then
        return false, "build_failed"
    end
    return P.SendFrame(frame)
end

function P.SendConsent(optedIn)
    return P.SendFrame(P.BuildConsent(optedIn))
end

function P.SendCommandConfirm(promptId, accepted)
    local frame = P.BuildCommandConfirm(promptId, accepted)
    if frame == nil then
        return false, "build_failed"
    end
    return P.SendFrame(frame)
end
