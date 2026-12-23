-- TwowVoiceCoexistence.lua
-- Non-invasive coexistence arbitration for Twow Voice.
--
-- Hard rules:
--   * NEVER writes game CVars and NEVER toggles MasterSoundEffects.
--   * Reads VoiceOver.SoundQueue:IsPlaying() through pcall only; never hooks or mutates VoiceOver.
--   * Never mutates AzerothVoices globals, SavedVariables, frames, prefixes, or slash commands.
--   * Own namespace: global TwowVoice (native bridge, optional), TwowVoiceProtocol, TwowVoiceCoexistence,
--     TwowVoiceUI, slash command /twv.
--
-- Optional native bridge contract (provided later by the 32-bit b7272 bridge):
--   TwowVoice.Build = 7272
--   TwowVoice.GetStatus() -> table { build=7272, ptt=bool, muted=bool, playing=bool,
--       stt={available=bool, loaded=bool, model=string}, tts={available, loaded, model}, proximity={available, loaded},
--       profiles={"auto" or more}, textOnly=bool }
--   TwowVoice.StopSpeaking(reason)
--   TwowVoice.SetMuted(bool), TwowVoice.SetVolume(number), TwowVoice.SetScope(string),
--   TwowVoice.SetProfile(string), TwowVoice.SetCloudConsent(bool)
--   TwowVoice.DeliverLine(line), TwowVoice.CancelLine(target, reason), TwowVoice.OnPolicy(policy)
--   TwowVoice.SetVoiceMode(1|2|3), TwowVoice.UpdateTalkerSpatial(routeIdHex, distYd, bearingRad),
--   TwowVoice.RemoveTalker(routeIdHex)
-- Every bridge call is feature-detected and wrapped in pcall; missing bridge fails closed to text.

TwowVoiceCoexistence = {}
local C = TwowVoiceCoexistence

C.NARRATION_HOLD_SECONDS = 1.5
C.BRIDGE_BUILD = 7272

C.NARRATION_EVENTS = {
    QUEST_DETAIL = true,
    QUEST_PROGRESS = true,
    QUEST_COMPLETE = true,
    QUEST_GREETING = true,
    QUEST_FINISHED = true,
    GOSSIP_SHOW = true,
    GOSSIP_CLOSED = true,
    QUEST_ACCEPTED = true,
    QUEST_TURNED_IN = true,
}

C.MUTE_CVARS = {
    "MasterSoundEffects",
    "Sound_EnableAllSound",
    "Sound_EnableSFX",
}

C.state = {
    lastNarrationEvent = nil,
    lastNarrationAt = -1000,
    pttActive = false,
    wasVoiceOverPlaying = false,
    cancelCount = 0,
    lastCancelReason = nil,
    lastCancelAt = 0,
}

function C.Now()
    if type(GetTime) == "function" then
        return GetTime()
    end
    return 0
end

local function isAddonLoadedSafe(name)
    if type(IsAddOnLoaded) == "function" then
        local ok, first, second = pcall(IsAddOnLoaded, name)
        if ok then
            if first == true or first == 1 or first == name then
                return true
            end
            if second == true or second == 1 or second == name then
                return true
            end
        end
    end
    return false
end

function C.IsVoiceOverLoaded()
    if isAddonLoadedSafe("AI_VoiceOver") or isAddonLoadedSafe("VoiceOver") then
        return true
    end
    if type(VoiceOver) == "table" then
        return true
    end
    return false
end

function C.IsAzerothVoicesLoaded()
    if isAddonLoadedSafe("AzerothVoices") then
        return true
    end
    if type(AzerothVoices) == "table" then
        return true
    end
    if AzerothVoicesEventFrame ~= nil then
        return true
    end
    return false
end

-- Read-only check of wow-voiceover's internal queue state. Returns boolean, source.
function C.IsVoiceOverPlaying()
    local vo = VoiceOver
    if type(vo) ~= "table" then
        return false, "not_loaded"
    end
    local queue = vo.SoundQueue
    if type(queue) ~= "table" then
        return false, "no_queue_api"
    end
    local fn = queue.IsPlaying
    if type(fn) ~= "function" then
        return false, "no_queue_api"
    end
    local ok, result = pcall(fn, queue)
    if not ok then
        return false, "api_error"
    end
    if result then
        return true, "api"
    end
    return false, "api"
end

-- Fail-safe VoiceOver state helper: returns true when VoiceOver is playing OR
-- when its state cannot be established reliably (loaded addon/table with a
-- missing or erroring SoundQueue API). Uncertain state blocks our audio.
function C.IsVoiceOverBlocking()
    local playing, source = C.IsVoiceOverPlaying()
    if playing then
        return true, "voiceover", source
    end
    if C.IsVoiceOverLoaded() and source ~= "api" then
        return true, "voiceover_state_uncertain", source
    end
    return false, "ok", source
end

function C.IsNarrationEvent(eventName)
    if type(eventName) ~= "string" then
        return false
    end
    if C.NARRATION_EVENTS[eventName] then
        return true
    end
    return false
end

function C.OnNarrationEvent(eventName)
    if not C.IsNarrationEvent(eventName) then
        return false
    end
    C.state.lastNarrationEvent = eventName
    C.state.lastNarrationAt = C.Now()
    C.CancelOurTts("voiceover_event")
    return true
end

function C.IsNarrationHoldActive()
    local now = C.Now()
    if (now - C.state.lastNarrationAt) < C.NARRATION_HOLD_SECONDS then
        return true
    end
    return false
end

local function hasBitFlag(value, flag)
    if type(value) ~= "number" or type(flag) ~= "number" or value <= 0 or flag <= 0 then
        return false
    end
    if value < flag then
        return false
    end
    local quotient = math.floor(value / flag)
    local remainder = quotient - math.floor(quotient / 2) * 2
    return remainder == 1
end

local function isTruthy(value)
    if value == true or value == 1 then
        return true
    end
    return false
end

-- Builds the Lua TwowVoice adapter over the flat b7272 native globals
-- (TwowVoiceNative_*) registered by twow-voice-bridge.dll on WoW's main thread.
-- Strict Lua 5.0 syntax; every call is wrapped in pcall and fails closed to text.
function C.EnsureNativeAdapter()
    if TwowVoice ~= nil then
        if type(TwowVoice) == "table" then
            return TwowVoice
        end
        return nil
    end
    if type(TwowVoiceNative_GetStatus) ~= "function" then
        return nil
    end

    local adapter = {}
    adapter.Build = C.BRIDGE_BUILD
    adapter.Native = true
    adapter._muted = false
    adapter._volume = 80
    adapter._scope = "say"
    adapter._profile = "auto"
    adapter._cloudConsent = false
    adapter._lastSttSeq = 0

    function adapter.GetStatus()
        if type(TwowVoiceNative_GetStatus) ~= "function" then
            return nil
        end
        local ok, build, ptt, muted, playing, textOnly, captureAvail, playbackAvail, stateCode, hostReady, sttAvail, ttsAvail, proxAvail, presetCode, policyFlags, relayReady, txPkts, rxPkts = pcall(TwowVoiceNative_GetStatus)
        if not ok then
            return nil
        end
        local buildNumber = tonumber(build)
        if buildNumber == nil then
            buildNumber = C.BRIDGE_BUILD
        end
        local ready = isTruthy(hostReady)
        local bridgeTextOnly = isTruthy(textOnly)
        if not ready then
            bridgeTextOnly = true
        end
        local sttAvailable = isTruthy(sttAvail)
        local ttsAvailable = isTruthy(ttsAvail)
        local proxAvailable = isTruthy(proxAvail)
        local profiles = { "auto" }
        if type(adapter._profile) == "string" and adapter._profile ~= "" and adapter._profile ~= "auto" then
            table.insert(profiles, adapter._profile)
        end
        return {
            build = buildNumber,
            ptt = isTruthy(ptt),
            muted = (isTruthy(muted) or adapter._muted == true),
            playing = isTruthy(playing),
            textOnly = bridgeTextOnly,
            ready = ready,
            captureAvailable = isTruthy(captureAvail),
            playbackAvailable = isTruthy(playbackAvail),
            bridgeState = tonumber(stateCode) or 0,
            presetCode = tonumber(presetCode) or 0,
            policyFlags = tonumber(policyFlags) or 0,
            relayReady = isTruthy(relayReady),
            txPackets = tonumber(txPkts) or 0,
            rxPackets = tonumber(rxPkts) or 0,
            stt = { available = sttAvailable, loaded = sttAvailable, model = "whisper-base-q8_0" },
            tts = { available = ttsAvailable, loaded = ttsAvailable, model = "pocket-tts-en-int8-2026-01-26" },
            proximity = { available = proxAvailable, loaded = proxAvailable },
            profiles = profiles,
        }
    end

    function adapter.DeliverLine(line)
        if type(line) ~= "table" then
            return false
        end
        if line.gateOk == false then
            return false
        end
        if type(TwowVoiceNative_DeliverLine) ~= "function" then
            return false
        end
        local expiry = tonumber(line.expiryMs)
        if expiry == nil then
            expiry = 15000
        end
        local lineFlags = tonumber(line.flags)
        if lineFlags == nil then
            lineFlags = 0
        end
        local ok, result = pcall(
            TwowVoiceNative_DeliverLine,
            tostring(line.msgId or ""),
            tostring(line.speakerGuid or "0"),
            tostring(line.scope or "say"),
            tostring(line.voiceKey or ""),
            tostring(line.lang or "en"),
            expiry,
            lineFlags,
            tostring(line.text or "")
        )
        if not ok then
            return false
        end
        return result ~= false and result ~= nil
    end

    function adapter.CancelLine(target, reason)
        if type(TwowVoiceNative_CancelLine) ~= "function" then
            return false
        end
        local ok, result = pcall(
            TwowVoiceNative_CancelLine,
            tostring(target or "scope:all"),
            tostring(reason or "")
        )
        if not ok then
            return false
        end
        return result ~= false and result ~= nil
    end

    function adapter.OnPolicy(policy)
        if type(policy) ~= "table" then
            return false
        end
        if type(TwowVoiceNative_OnPolicy) ~= "function" then
            return false
        end
        local flags = tonumber(policy.policyFlags)
        if flags == nil then
            flags = 0
        end
        local textOnly = (policy.policyTextOnly == true) or hasBitFlag(flags, 128) or hasBitFlag(flags, 2048)
        if hasBitFlag(flags, 256) and hasBitFlag(flags, 512) then
            textOnly = true
        end
        local ok, result = pcall(
            TwowVoiceNative_OnPolicy,
            tostring(policy.effectivePreset or "hybrid"),
            flags,
            tostring(policy.voiceCatalogVersion or ""),
            policy.cloudOptInRequired == true,
            policy.locked == true,
            textOnly,
            policy.worldChatAudioEnabled == true
        )
        if not ok then
            return false
        end
        return result ~= false and result ~= nil
    end

    function adapter.StopSpeaking(reason)
        if type(TwowVoiceNative_StopSpeaking) ~= "function" then
            return false
        end
        local ok, result = pcall(TwowVoiceNative_StopSpeaking, tostring(reason or ""))
        if not ok then
            return false
        end
        return result ~= false and result ~= nil
    end

    function adapter.RequestTicketClaim()
        if type(TwowVoiceNative_RequestTicketClaim) ~= "function" then
            return false
        end
        local ok, result = pcall(TwowVoiceNative_RequestTicketClaim)
        if not ok then
            return false
        end
        return result ~= false and result ~= nil
    end

    function adapter.PollStt()
        if type(TwowVoiceNative_PollStt) ~= "function" then
            return nil
        end
        local ok, valid, seq, jobId, flags, confidence, lang, text = pcall(TwowVoiceNative_PollStt)
        if not ok or not isTruthy(valid) then
            return nil
        end
        local flagNumber = tonumber(flags) or 0
        local seqNumber = tonumber(seq) or 0
        if seqNumber ~= 0 and seqNumber == adapter._lastSttSeq then
            return nil
        end
        if seqNumber ~= 0 then
            adapter._lastSttSeq = seqNumber
        end
        return {
            valid = true,
            seq = seqNumber,
            jobId = tonumber(jobId) or 0,
            flags = flagNumber,
            confidence = tonumber(confidence) or 0,
            lang = tostring(lang or "en"),
            text = tostring(text or ""),
            tainted = hasBitFlag(flagNumber, 8),
        }
    end

    function adapter.SetMuted(muted)
        adapter._muted = (muted == true)
        if type(TwowVoiceNative_SetMuted) == "function" then
            pcall(TwowVoiceNative_SetMuted, adapter._muted)
        end
        return true
    end

    function adapter.SetMediaTicket(relayHost, relayPort, ticketHost, ticketPort, claimId, claimToken)
        if type(TwowVoiceNative_SetMediaTicket) ~= "function" then
            return false
        end
        local ok, result = pcall(
            TwowVoiceNative_SetMediaTicket,
            tostring(relayHost or ""),
            tonumber(relayPort) or 0,
            tostring(ticketHost or ""),
            tonumber(ticketPort) or 0,
            tostring(claimId or ""),
            tostring(claimToken or "")
        )
        if not ok then
            return false
        end
        return result ~= false and result ~= nil
    end

    function adapter.SetPtt(pressed)
        if type(TwowVoiceNative_SetPtt) ~= "function" then
            return false
        end
        local ok, result = pcall(TwowVoiceNative_SetPtt, pressed and true or false)
        if not ok then
            return false
        end
        return result ~= false and result ~= nil
    end

    function adapter.SetVoiceMode(mode)
        if type(TwowVoiceNative_SetVoiceMode) ~= "function" then
            return false
        end
        local modeNum = tonumber(mode)
        if modeNum == nil or (modeNum - modeNum) ~= 0 then
            modeNum = 1
        end
        modeNum = math.floor(modeNum)
        if modeNum < 1 then
            modeNum = 1
        elseif modeNum > 3 then
            modeNum = 3
        end
        local ok, result = pcall(TwowVoiceNative_SetVoiceMode, modeNum)
        if not ok then
            return false
        end
        return result ~= false and result ~= nil
    end

    function adapter.UpdateTalkerSpatial(routeId, distYards, bearingRad)
        if type(TwowVoiceNative_UpdateTalkerSpatial) ~= "function" then
            return false
        end
        local dist = tonumber(distYards)
        if dist == nil or (dist - dist) ~= 0 then
            dist = 0
        end
        local bearing = tonumber(bearingRad)
        if bearing == nil or (bearing - bearing) ~= 0 then
            bearing = 0
        end
        local ok, result = pcall(TwowVoiceNative_UpdateTalkerSpatial, routeId, dist, bearing)
        if not ok then
            return false
        end
        return result ~= false and result ~= nil
    end

    function adapter.RemoveTalker(routeId)
        if type(TwowVoiceNative_RemoveTalker) ~= "function" then
            return false
        end
        local ok, result = pcall(TwowVoiceNative_RemoveTalker, routeId)
        if not ok then
            return false
        end
        return result ~= false and result ~= nil
    end

    function adapter.SetMuteWhenMinimized(enable)
        if type(TwowVoiceNative_SetMuteWhenMinimized) ~= "function" then
            return false
        end
        local ok, result = pcall(TwowVoiceNative_SetMuteWhenMinimized, enable and true or false)
        if not ok then
            return false
        end
        return result ~= false and result ~= nil
    end

    function adapter.SetFullDuplex(enable)
        if type(TwowVoiceNative_SetFullDuplex) ~= "function" then
            return false
        end
        local ok, result = pcall(TwowVoiceNative_SetFullDuplex, enable and true or false)
        if not ok then
            return false
        end
        return result ~= false and result ~= nil
    end

    function adapter.SetSpatialRange(minYards, maxYards)
        if type(TwowVoiceNative_SetSpatialRange) ~= "function" then
            return false
        end
        local minYd = tonumber(minYards)
        local maxYd = tonumber(maxYards)
        if minYd == nil or maxYd == nil then
            return false
        end
        local ok, result = pcall(TwowVoiceNative_SetSpatialRange, minYd, maxYd)
        if not ok then
            return false
        end
        return result ~= false and result ~= nil
    end

    function adapter.SetSpatialAudioEnabled(enable)
        if type(TwowVoiceNative_SetSpatialAudioEnabled) ~= "function" then
            return false
        end
        local ok, result = pcall(TwowVoiceNative_SetSpatialAudioEnabled, enable and true or false)
        if not ok then
            return false
        end
        return result ~= false and result ~= nil
    end

    function adapter.SetVolume(value)
        local num = tonumber(value)
        if num ~= nil then
            if num < 0 then
                num = 0
            elseif num > 100 then
                num = 100
            end
            adapter._volume = math.floor(num + 0.5)
            if type(TwowVoiceNative_SetVolume) == "function" then
                pcall(TwowVoiceNative_SetVolume, adapter._volume)
            end
        end
        return true
    end

    function adapter.SetScope(scope)
        adapter._scope = tostring(scope or "say")
        return true
    end

    function adapter.SetProfile(key)
        adapter._profile = string.lower(tostring(key or "auto"))
        return true
    end

    function adapter.SetCloudConsent(enabled)
        adapter._cloudConsent = (enabled == true)
        return true
    end

    function adapter.SetDebug(enabled)
        if type(TwowVoiceNative_SetDebug) == "function" then
            pcall(TwowVoiceNative_SetDebug, enabled and true or false)
        end
        return true
    end

    function adapter.GetActiveSpeakers()
        if type(TwowVoiceNative_GetActiveSpeakers) ~= "function" then
            return false, false, ""
        end
        local ok, selfAudible, tts2dAudible, csv = pcall(TwowVoiceNative_GetActiveSpeakers)
        if not ok then
            return false, false, ""
        end
        return isTruthy(selfAudible), isTruthy(tts2dAudible), tostring(csv or "")
    end

    TwowVoice = adapter
    return adapter
end

function C.GetNativeBridge()
    local bridge = TwowVoice
    if type(bridge) ~= "table" then
        bridge = C.EnsureNativeAdapter()
    end
    if type(bridge) ~= "table" then
        return nil
    end
    return bridge
end

function C.GetActiveSpeakers()
    local bridge = C.GetNativeBridge()
    if bridge ~= nil and type(bridge.GetActiveSpeakers) == "function" then
        local ok, selfAudible, tts2dAudible, csv = pcall(bridge.GetActiveSpeakers)
        if ok then
            return isTruthy(selfAudible), isTruthy(tts2dAudible), tostring(csv or "")
        end
    elseif type(TwowVoiceNative_GetActiveSpeakers) == "function" then
        local ok, selfAudible, tts2dAudible, csv = pcall(TwowVoiceNative_GetActiveSpeakers)
        if ok then
            return isTruthy(selfAudible), isTruthy(tts2dAudible), tostring(csv or "")
        end
    end
    return false, false, ""
end

-- Validates bridge build 7272 fail-closed and reads status. Returns status, reason.
function C.GetBridgeStatus()
    local bridge = C.GetNativeBridge()
    if bridge == nil then
        return nil, "missing"
    end
    if type(bridge.GetStatus) ~= "function" then
        return nil, "no_status_api"
    end
    local ok, status = pcall(bridge.GetStatus)
    if not ok or type(status) ~= "table" then
        return nil, "status_error"
    end
    local build = status.build
    if build == nil then
        build = bridge.Build
    end
    if build == nil then
        return nil, "build_unverified"
    end
    local buildNumber = tonumber(build)
    if buildNumber ~= C.BRIDGE_BUILD then
        return nil, "build_mismatch"
    end
    return status, "ok"
end

function C.CallBridge0(funcName)
    local bridge = C.GetNativeBridge()
    if bridge == nil then
        return false, "missing"
    end
    local fn = bridge[funcName]
    if type(fn) ~= "function" then
        return false, "no_function"
    end
    local ok, result = pcall(fn)
    if not ok then
        return false, "call_error"
    end
    return true, result
end

function C.CallBridge1(funcName, arg1)
    local bridge = C.GetNativeBridge()
    if bridge == nil then
        return false, "missing"
    end
    local fn = bridge[funcName]
    if type(fn) ~= "function" then
        return false, "no_function"
    end
    local ok, result = pcall(fn, arg1)
    if not ok then
        return false, "call_error"
    end
    return true, result
end

function C.CallBridge2(funcName, arg1, arg2)
    local bridge = C.GetNativeBridge()
    if bridge == nil then
        return false, "missing"
    end
    local fn = bridge[funcName]
    if type(fn) ~= "function" then
        return false, "no_function"
    end
    local ok, result = pcall(fn, arg1, arg2)
    if not ok then
        return false, "call_error"
    end
    return true, result
end

function C.CallBridge3(funcName, arg1, arg2, arg3)
    local bridge = C.GetNativeBridge()
    if bridge == nil then
        return false, "missing"
    end
    local fn = bridge[funcName]
    if type(fn) ~= "function" then
        return false, "no_function"
    end
    local ok, result = pcall(fn, arg1, arg2, arg3)
    if not ok then
        return false, "call_error"
    end
    return true, result
end

local function isFullDuplexEnabled()
    if type(TwowVoiceUI) == "table" and type(TwowVoiceUI.db) == "table" then
        return TwowVoiceUI.db.fullDuplex == true
    end
    if type(TwowVoiceDB) == "table" then
        return TwowVoiceDB.fullDuplex == true
    end
    return false
end

function C.SetPttActive(active)
    local nextState = false
    if active then
        nextState = true
    end
    if nextState and not C.state.pttActive and not isFullDuplexEnabled() then
        C.CancelOurTts("ptt")
    end
    C.state.pttActive = nextState
    C.CallBridge1("SetPtt", nextState)
    return nextState
end

function C.IsPttActive()
    return C.state.pttActive == true
end

function C.UpdateFromBridge(status)
    if type(status) ~= "table" then
        return
    end
    if status.ptt and not C.state.pttActive and not isFullDuplexEnabled() then
        C.CancelOurTts("ptt")
    end
    C.state.pttActive = status.ptt and true or false
end

function C.CancelOurTts(reason)
    local text = tostring(reason or "unspecified")
    if string.len(text) > 64 then
        text = string.sub(text, 1, 64)
    end
    C.state.cancelCount = C.state.cancelCount + 1
    C.state.lastCancelReason = text
    C.state.lastCancelAt = C.Now()
    local bridge = C.GetNativeBridge()
    if bridge ~= nil and type(bridge.StopSpeaking) == "function" then
        local ok = pcall(bridge.StopSpeaking, text)
        if ok then
            return true
        end
    end
    return false
end

function C.Tick()
    local blocking, reason = C.IsVoiceOverBlocking()
    local isBlocking = blocking and true or false
    if isBlocking and not C.state.wasVoiceOverPlaying then
        C.CancelOurTts(reason)
    end
    if isBlocking ~= C.state.wasVoiceOverPlaying and type(TwowVoiceNative_NotifyVoiceOver) == "function" then
        pcall(TwowVoiceNative_NotifyVoiceOver, isBlocking)
    end
    C.state.wasVoiceOverPlaying = isBlocking
    return true
end

-- Read-only game mute policy check. Uses GetCVar only; never writes game CVars.
function C.GameSoundMuted()
    if type(GetCVar) ~= "function" then
        return false, "no_cvar_api"
    end
    local foundName = nil
    for i = 1, table.getn(C.MUTE_CVARS) do
        local cvarName = C.MUTE_CVARS[i]
        local ok, value = pcall(GetCVar, cvarName)
        if ok and value ~= nil then
            local num = tonumber(value)
            if num ~= nil then
                if foundName == nil then
                    foundName = cvarName
                end
                if num == 0 then
                    return true, cvarName
                end
            end
        end
    end
    if foundName ~= nil then
        return false, foundName
    end
    return false, "no_cvar"
end

-- Audio gate for our local TTS/bot audio. Priority: user mute -> VoiceOver -> PTT -> game mute -> bridge.
function C.GetAudioGate(userMuted, cachedStatus)
    if userMuted then
        return false, "user_muted", "addon_preference"
    end
    local playing, source = C.IsVoiceOverPlaying()
    if playing then
        return false, "voiceover", source
    end
    -- Fail safe: if VoiceOver is loaded but its queue state is unavailable or
    -- errored, do not risk speaking over active quest narration.
    if C.IsVoiceOverLoaded() and source ~= "api" then
        return false, "voiceover_state_uncertain", source
    end
    if C.IsNarrationHoldActive() then
        return false, "voiceover_event_hold", C.state.lastNarrationEvent or ""
    end
    if C.state.pttActive then
        return false, "ptt", "capture_active"
    end
    local muted, cvarName = C.GameSoundMuted()
    if muted then
        return false, "game_muted", cvarName
    end
    local status, bridgeReason
    if type(cachedStatus) == "table" then
        status, bridgeReason = cachedStatus, "ok"
    else
        status, bridgeReason = C.GetBridgeStatus()
    end
    if status == nil then
        return false, "no_native_bridge", bridgeReason
    end
    if status.muted == true then
        return false, "bridge_muted", "native_bridge"
    end
    if status.textOnly == true then
        return false, "bridge_text_only", "native_bridge"
    end
    return true, "ok", ""
end

function C.GetDiagnostics(cachedStatus)
    local voLoaded = C.IsVoiceOverLoaded()
    local voPlaying, voSource = C.IsVoiceOverPlaying()
    local bridge, bridgeReason
    if type(cachedStatus) == "table" then
        bridge, bridgeReason = cachedStatus, "ok"
    else
        bridge, bridgeReason = C.GetBridgeStatus()
    end
    local gameMuted, cvarName = C.GameSoundMuted()
    local queueApi = (voSource == "api")
    return {
        voiceOverLoaded = voLoaded,
        voiceOverPlaying = voPlaying,
        voiceOverQueueApi = queueApi,
        voiceOverSource = voSource,
        voiceOverStateUncertain = (voLoaded and voSource ~= "api"),
        narrationHoldActive = C.IsNarrationHoldActive(),
        lastNarrationEvent = C.state.lastNarrationEvent,
        azerothVoicesLoaded = C.IsAzerothVoicesLoaded(),
        nativeBridgeAvailable = (bridge ~= nil),
        nativeBridgeReason = bridgeReason,
        gameSoundMuted = gameMuted,
        gameCvarName = cvarName,
        pttActive = (C.state.pttActive == true),
        cancelCount = C.state.cancelCount,
        lastCancelReason = C.state.lastCancelReason,
        lastCancelAt = C.state.lastCancelAt,
    }
end

-- Startup adapter: if twow-voice-bridge.dll already registered the flat b7272
-- TwowVoiceNative_* globals, expose the Lua TwowVoice table immediately.
if type(TwowVoice) ~= "table" and type(TwowVoiceNative_GetStatus) == "function" then
    C.EnsureNativeAdapter()
end
