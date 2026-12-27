-- TwowVoiceUI.lua
-- Modern, tabbed Lua 5.0-safe panel, minimap button, keybinds, and /twv command for Twow Voice.
--
-- Coexistence:
--   * Slash commands /twv and /twowvoice only. Never /vo or AzerothVoices commands.
--   * Does not modify AzerothVoices globals, SavedVariables, frames, or prefixes.
--   * Never writes game CVars; coexistence module reads game mute CVars only.

TwowVoiceUI = {}
local UI = TwowVoiceUI
local P = TwowVoiceProtocol
local C = TwowVoiceCoexistence

BINDING_HEADER_TWOWVOICE = "Twow Voice"
BINDING_NAME_TWOWVOICE_PTT_HOLD = "Push-to-Talk (Hold)"
BINDING_NAME_TWOWVOICE_PTT_TOGGLE = "Toggle Push-to-Talk"
BINDING_NAME_TWOWVOICE_TOGGLE_PANEL = "Toggle Voice Panel"
BINDING_NAME_TWOWVOICE_TOGGLE_MUTE = "Mute / Unmute Playback"
BINDING_NAME_TWOWVOICE_SKIP_LINE = "Skip Current Voice Line"

UI.ADDON_NAME = "TwowVoice"
UI.VERSION = "0.2.0"
UI.DEFAULT_SCOPE = "party"
UI.SCOPES = P.SCOPE_LIST
UI.BUILTIN_PIPER_PROFILES = {
    "human_male",
    "human_female",
    "dwarf_male",
    "dwarf_female",
    "nightelf_male",
    "nightelf_female",
    "gnome_male",
    "gnome_female",
    "orc_male",
    "orc_female",
    "undead_male",
    "undead_female",
    "tauren_male",
    "tauren_female",
    "troll_male",
    "troll_female",
    "bloodelf_male",
    "bloodelf_female",
    "goblin_male",
    "goblin_female",
    "draenei_male",
    "draenei_female",
    "worgen_male",
    "worgen_female",
    "pandaren_male",
    "pandaren_female",
    "leaders",
    "murloc",
}
UI.PRESET_LIST = { "hybrid", "cloud", "custom" }
UI.STT_ACTIONS = { "auto" }
UI.MINIMAP_ICON = "Interface\\AddOns\\TwowVoice\\Textures\\MicIcon"
UI.sessionStarted = false
UI.lastMessage = ""
UI.suppressEvents = false
UI.updateElapsed = 0
UI.helloCount = 0
UI.activeTab = 1
UI.lastHeardText = "None yet"
UI.VOICE_MODE_LIST = { "players", "both", "bots" }
UI.VOICE_MODE_LABELS = {
    players = "Players Only",
    both = "Players + Bots",
    bots = "Bots Only",
}
UI.VOICE_MODE_NUM = {
    players = 1,
    both = 2,
    bots = 3,
}
UI.VOICE_MODE_HELP = {
    players = "Real players hear you nearby. Bots/NPCs cannot hear your mic.",
    both = "Players hear you AND nearby bots/NPCs reply by voice (hidden text if checked).",
    bots = "Mic types into your chat box (no player voice). Bots reply normally in chat.",
}
UI.VOICE_MODE_CAPS_DELAY = 0.2
UI.VOICE_MODE_DEBOUNCE = 0.15
UI.VOICE_PREFS_DEBOUNCE = 0.25
UI.effectiveVoiceMode = "players"
UI.effectiveHideBotChat = false
UI.voiceModeRevision = 0
UI.voiceModeReason = "awaiting_caps"
UI.voiceModePendingSyncAt = nil
UI.voicePrefsPendingSyncAt = nil
UI.serverVoicePrefs = nil
UI.voicePrefsSentOnLogin = false
UI.serverSttLang = nil
UI.sttLangSentOnLogin = false
UI.serverPartyVoice = nil
UI.partyVoiceSentOnLogin = false
UI.serverSelfVoice = nil
UI.selfVoiceSentOnLogin = false
UI.serverProxHuman = nil
UI.proxHumanSentOnLogin = false
UI.talkerMap = {}
UI.speaking2dMap = {}
UI.speakerUpdateElapsed = 0
UI.activeByGuid = {}
UI.activeByName = {}
UI.knownSpeakerNames = {}
UI.subtitleFrame = nil
UI.subtitleExpiresAt = 0
UI.lastSubtitleKey = ""
UI.lastSubtitleAt = 0
UI.unitIndicatorFrames = {}
UI.nameplateCache = {}
UI.nameplateIcons = {}
UI._plateInspectState = { hasStatusBar = false, hasTexture = false, nameRegion = nil }
UI.PARTY_UNITS = { "party1", "party2", "party3", "party4" }
UI.PARTY_FRAME_KEYS = { "PartyMemberFrame1", "PartyMemberFrame2", "PartyMemberFrame3", "PartyMemberFrame4" }
UI.PF_PARTY_KEYS = { "pfParty1", "pfParty2", "pfParty3", "pfParty4" }
UI.LUF_PARTY_KEYS = { "LUFUnitparty1", "LUFUnitparty2", "LUFUnitparty3", "LUFUnitparty4" }

local function capitalize(s)
    s = tostring(s or "")
    if string.len(s) == 0 then
        return ""
    end
    return string.upper(string.sub(s, 1, 1)) .. string.sub(s, 2)
end

local function safeChatText(s)
    local text = tostring(s or "")
    if string.len(text) > 160 then
        text = string.sub(text, 1, 160)
    end
    text = string.gsub(text, "|", "||")
    return text
end

local function trimText(s)
    local text = tostring(s or "")
    local _, _, trimmed = string.find(text, "^%s*(.-)%s*$")
    return trimmed or ""
end

local function normalizeGuid(g)
    if type(P.NormalizeGuidHex) == "function" then
        return P.NormalizeGuidHex(g)
    end
    if type(g) ~= "string" then
        return nil
    end
    local s = string.lower(g)
    if string.sub(s, 1, 2) == "0x" then
        s = string.sub(s, 3)
    end
    if s == "" or not string.find(s, "^%x+$") then
        return nil
    end
    local _, _, trimmed = string.find(s, "^0*(%x+)$")
    if trimmed == nil or trimmed == "" then
        return "0"
    end
    return trimmed
end

local function normalizeRouteId(r)
    if type(P.NormalizeRouteIdHex) == "function" then
        return P.NormalizeRouteIdHex(r)
    end
    if type(r) ~= "string" then
        return nil
    end
    local s = string.lower(r)
    if string.sub(s, 1, 2) == "0x" then
        s = string.sub(s, 3)
    end
    local len = string.len(s)
    if len == 0 or len > 16 or not string.find(s, "^%x+$") then
        return nil
    end
    if len < 16 then
        s = string.rep("0", 16 - len) .. s
    end
    return s
end

local function getOrCreateIndicator(parentFrame, key, size, anchorPoint, relPoint, offX, offY)
    if parentFrame == nil or type(CreateFrame) ~= "function" then
        return nil
    end
    local existing = nil
    if key ~= nil then
        existing = UI.unitIndicatorFrames[key]
        if existing ~= nil and existing:GetParent() == parentFrame then
            return existing
        end
    end
    local ind = CreateFrame("Frame", nil, parentFrame)
    ind:SetWidth(size or 18)
    ind:SetHeight(size or 18)
    local parentLevel = 1
    if type(parentFrame.GetFrameLevel) == "function" then
        local ok, lvl = pcall(parentFrame.GetFrameLevel, parentFrame)
        if ok and type(lvl) == "number" then
            parentLevel = lvl
        end
    end
    ind:SetFrameLevel(parentLevel + 4)
    ind:SetPoint(anchorPoint or "TOPLEFT", parentFrame, relPoint or "TOPLEFT", offX or 0, offY or 0)
    local tex = ind:CreateTexture(nil, "OVERLAY")
    tex:SetAllPoints(ind)
    tex:SetTexture(UI.MINIMAP_ICON)
    tex:SetTexCoord(0.08, 0.92, 0.08, 0.92)
    tex:SetVertexColor(0.35, 1.0, 0.45)
    ind.icon = tex
    ind:Hide()
    if key ~= nil then
        UI.unitIndicatorFrames[key] = ind
    end
    return ind
end

local function setIndicatorVisible(ind, visible, level)
    if ind == nil then
        return
    end
    if visible then
        local lvl = tonumber(level) or 50
        if lvl < 0 then
            lvl = 0
        elseif lvl > 100 then
            lvl = 100
        end
        local alpha = 0.70 + (lvl / 100) * 0.30
        if ind.icon ~= nil then
            ind.icon:SetVertexColor(0.35, 1.0, 0.45)
            ind.icon:SetAlpha(alpha)
        end
        ind:SetAlpha(alpha)
        ind:Show()
    else
        ind:Hide()
    end
end

local function updateUnitFrameIndicator(frame, key, show, level, size, anchorPoint, relPoint, offX, offY)
    if frame == nil then
        return
    end
    local ind = UI.unitIndicatorFrames[key]
    if not show or not frame:IsShown() then
        if ind ~= nil then
            ind:Hide()
        end
        return
    end
    if ind == nil or ind:GetParent() ~= frame then
        ind = getOrCreateIndicator(frame, key, size, anchorPoint, relPoint, offX, offY)
    end
    setIndicatorVisible(ind, true, level)
end

local function matchUnit(unit)
    if type(UnitExists) ~= "function" then
        return false, 0
    end
    local ok, exists, guid = pcall(UnitExists, unit)
    if not ok or not exists then
        return false, 0
    end
    if type(guid) == "string" and guid ~= "" then
        local norm = normalizeGuid(guid)
        if norm ~= nil and norm ~= "0" then
            local lvl = UI.activeByGuid[norm]
            if lvl ~= nil then
                return true, lvl
            end
        end
    end
    if type(UnitName) == "function" then
        local okName, name = pcall(UnitName, unit)
        if okName and type(name) == "string" and name ~= "" then
            local lvl = UI.activeByName[string.lower(name)]
            if lvl ~= nil then
                return true, lvl
            end
        end
    end
    return false, 0
end

local function inspectPlateChild(ch, state)
    if ch == nil or type(ch.GetObjectType) ~= "function" then
        return
    end
    local ok, objType = pcall(ch.GetObjectType, ch)
    if ok and objType == "StatusBar" then
        state.hasStatusBar = true
    end
end

local function inspectPlateChildren8(state, c1, c2, c3, c4, c5, c6, c7, c8)
    inspectPlateChild(c1, state)
    inspectPlateChild(c2, state)
    inspectPlateChild(c3, state)
    inspectPlateChild(c4, state)
    inspectPlateChild(c5, state)
    inspectPlateChild(c6, state)
    inspectPlateChild(c7, state)
    inspectPlateChild(c8, state)
end

local function inspectPlateRegion(r, state)
    if r == nil or type(r.GetObjectType) ~= "function" then
        return
    end
    local ok, objType = pcall(r.GetObjectType, r)
    if not ok then
        return
    end
    if objType == "Texture" then
        if not state.hasTexture and type(r.GetTexture) == "function" then
            local okTex, texPath = pcall(r.GetTexture, r)
            if okTex and type(texPath) == "string" then
                if string.find(texPath, "UI%-TargetingFrame%-Flash") or string.find(texPath, "UI%-Tooltip%-Border") then
                    state.hasTexture = true
                end
            end
        end
    elseif objType == "FontString" then
        if state.nameRegion == nil and type(r.IsShown) == "function" and r:IsShown() and type(r.GetText) == "function" then
            local okTxt, txt = pcall(r.GetText, r)
            if okTxt and type(txt) == "string" and txt ~= "" and txt ~= "??" and not string.find(txt, "^%d+$") then
                state.nameRegion = r
            end
        end
    end
end

local function inspectPlateRegions16(state, r1, r2, r3, r4, r5, r6, r7, r8, r9, r10, r11, r12, r13, r14, r15, r16)
    inspectPlateRegion(r1, state)
    inspectPlateRegion(r2, state)
    inspectPlateRegion(r3, state)
    inspectPlateRegion(r4, state)
    inspectPlateRegion(r5, state)
    inspectPlateRegion(r6, state)
    inspectPlateRegion(r7, state)
    inspectPlateRegion(r8, state)
    inspectPlateRegion(r9, state)
    inspectPlateRegion(r10, state)
    inspectPlateRegion(r11, state)
    inspectPlateRegion(r12, state)
    inspectPlateRegion(r13, state)
    inspectPlateRegion(r14, state)
    inspectPlateRegion(r15, state)
    inspectPlateRegion(r16, state)
end

local function scanPlateBatch8(ui, p1, p2, p3, p4, p5, p6, p7, p8)
    if p1 ~= nil then ui:UpdateNameplateIndicator(p1) end
    if p2 ~= nil then ui:UpdateNameplateIndicator(p2) end
    if p3 ~= nil then ui:UpdateNameplateIndicator(p3) end
    if p4 ~= nil then ui:UpdateNameplateIndicator(p4) end
    if p5 ~= nil then ui:UpdateNameplateIndicator(p5) end
    if p6 ~= nil then ui:UpdateNameplateIndicator(p6) end
    if p7 ~= nil then ui:UpdateNameplateIndicator(p7) end
    if p8 ~= nil then ui:UpdateNameplateIndicator(p8) end
end

local function scanWorldChildren64(
    ui,
    c1, c2, c3, c4, c5, c6, c7, c8,
    c9, c10, c11, c12, c13, c14, c15, c16,
    c17, c18, c19, c20, c21, c22, c23, c24,
    c25, c26, c27, c28, c29, c30, c31, c32,
    c33, c34, c35, c36, c37, c38, c39, c40,
    c41, c42, c43, c44, c45, c46, c47, c48,
    c49, c50, c51, c52, c53, c54, c55, c56,
    c57, c58, c59, c60, c61, c62, c63, c64
)
    scanPlateBatch8(ui, c1, c2, c3, c4, c5, c6, c7, c8)
    scanPlateBatch8(ui, c9, c10, c11, c12, c13, c14, c15, c16)
    scanPlateBatch8(ui, c17, c18, c19, c20, c21, c22, c23, c24)
    scanPlateBatch8(ui, c25, c26, c27, c28, c29, c30, c31, c32)
    scanPlateBatch8(ui, c33, c34, c35, c36, c37, c38, c39, c40)
    scanPlateBatch8(ui, c41, c42, c43, c44, c45, c46, c47, c48)
    scanPlateBatch8(ui, c49, c50, c51, c52, c53, c54, c55, c56)
    scanPlateBatch8(ui, c57, c58, c59, c60, c61, c62, c63, c64)
end

local function isValidUiScope(s)
    if type(s) ~= "string" then
        return false
    end
    for i = 1, table.getn(UI.SCOPES) do
        if UI.SCOPES[i] == s then
            return true
        end
    end
    return false
end

local function isValidSttAction(s)
    if type(s) ~= "string" then
        return false
    end
    for i = 1, table.getn(UI.STT_ACTIONS) do
        if UI.STT_ACTIONS[i] == s then
            return true
        end
    end
    return false
end

local function sttActionLabel(action)
    if P.IsSttAutoAllChannelsEnabled() then
        return "Auto (Active Chat - All Channels)"
    end
    return "Auto (Active Chat - Say / Party)"
end

local function isValidVoiceMode(mode)
    if type(mode) ~= "string" then
        return false
    end
    return P.VOICE_MODES[mode] == true
end

local function isValidSttLangMode(mode)
    if type(mode) ~= "string" then
        return false
    end
    return mode == "primary" or mode == "pair" or mode == "auto"
end

local function sttLangModeLabel(mode)
    if mode == "primary" then
        return "Primary"
    elseif mode == "pair" then
        return "Dual"
    elseif mode == "auto" then
        return "Auto"
    end
    return "Primary"
end

local function voiceModeLabel(mode)
    local label = UI.VOICE_MODE_LABELS[mode]
    if label ~= nil then
        return label
    end
    return "Unknown"
end

local function voiceModeNumber(mode)
    local num = UI.VOICE_MODE_NUM[mode]
    if num == nil then
        return 1
    end
    return num
end

local function voiceModeHelp(mode)
    local help = UI.VOICE_MODE_HELP[mode]
    if help ~= nil then
        return help
    end
    return UI.VOICE_MODE_HELP.players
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

local function isSafeProfileKey(s)
    if s == "auto" then
        return true
    end
    if type(s) ~= "string" then
        return false
    end
    local len = string.len(s)
    if len == 0 or len > 32 then
        return false
    end
    if string.find(s, "^[%w_%-%.]+:[%w_%-%.]+$") then
        return true
    end
    if string.find(s, "^[%w_%-%.]+$") then
        return true
    end
    return false
end

local function isValidPreset(s)
    for i = 1, table.getn(UI.PRESET_LIST) do
        if UI.PRESET_LIST[i] == s then
            return true
        end
    end
    return false
end

local function getBridgeStatusSafe()
    local ok, status, reason = pcall(C.GetBridgeStatus)
    if not ok then
        return nil, "bridge_error"
    end
    return status, reason
end

local function HasBridgeMethod(methodName)
    if type(methodName) ~= "string" or methodName == "" then
        return false
    end
    local bridge = C.GetNativeBridge()
    if type(bridge) ~= "table" then
        return false
    end
    return type(bridge[methodName]) == "function"
end

local function bridgeComponentAvailable(status, key)
    if type(status) ~= "table" then
        return false
    end
    local comp = status[key]
    if type(comp) == "table" then
        if comp.available == false then
            return false
        end
        if comp.loaded == false then
            return false
        end
        return true
    elseif comp == false then
        return false
    elseif comp == true then
        return true
    elseif comp == nil then
        if status.ready == true then
            return true
        end
        return false
    end
    return false
end

function UI:Chat(text)
    local message = "|cff33ccff[TwowVoice]|r " .. tostring(text or "")
    self.lastMessage = message
    if DEFAULT_CHAT_FRAME ~= nil and DEFAULT_CHAT_FRAME.AddMessage ~= nil then
        DEFAULT_CHAT_FRAME:AddMessage(message)
    end
end

function UI:DebugChat(text)
    if self.db ~= nil and self.db.debug then
        self:Chat("|cff88e0ff[DBG]|r " .. tostring(text or ""))
    end
end

local function defaultDB()
    return {
        version = 2,
        muted = false,
        muteWhenMinimized = false,
        fullDuplex = false,
        volume = 100,
        cloudConsent = false,
        worldChatAudio = false,
        autoScope = true,
        scope = UI.DEFAULT_SCOPE,
        preferredPreset = "hybrid",
        voiceProfile = "auto",
        sttAction = "auto",
        sttLangMode = "primary",
        voiceMode = "both",
        hideBotChat = true,
        showMySpokenText = false,
        proxHumanVoices = false,
        proxHumanVoicesCustom = false,
        spatialCustom = false,
        spatialMinRange = 8,
        spatialMaxRange = 40,
        botsHearRadius = 40,
        spatialStereoPan = true,
        spatialIncludeParty = false,
        showSpeakingIndicators = true,
        showSelfSpeakingIndicator = true,
        showOverheadSpeakingIndicators = true,
        subtitlesEnabled = true,
        selfSubtitlesEnabled = true,
        chatSubtitlesEnabled = true,
        multiSubtitlesEnabled = true,
        subtitlesLocked = false,
        subtitlePoint = nil,
        subtitleRelPoint = nil,
        subtitleX = 0,
        subtitleY = 140,
        subtitleWidth = 480,
        subtitleHeight = 0,
        subtitleFontSize = 12,
        mutedSpeakers = {},
        partyVoiceEnabled = true,
        selfVoiceEnabled = true,
        panelPoint = nil,
        panelRelPoint = nil,
        panelX = 0,
        panelY = 0,
        minimapAngle = 225,
        minimapHide = false,
        debug = false,
    }
end

function UI:InitDB()
    if type(TwowVoiceDB) ~= "table" then
        TwowVoiceDB = {}
    end
    local db = TwowVoiceDB
    local def = defaultDB()
    db.version = def.version
    if type(db.muted) ~= "boolean" then
        db.muted = def.muted
    end
    if type(db.muteWhenMinimized) ~= "boolean" then
        db.muteWhenMinimized = def.muteWhenMinimized
    end
    if type(db.fullDuplex) ~= "boolean" then
        db.fullDuplex = def.fullDuplex
    end
    local vol = tonumber(db.volume)
    if vol == nil then
        vol = def.volume
    end
    vol = math.floor(vol + 0.5)
    if vol < 0 then
        vol = 0
    elseif vol > 100 then
        vol = 100
    end
    db.volume = vol
    if type(db.cloudConsent) ~= "boolean" then
        db.cloudConsent = def.cloudConsent
    end
    if type(db.worldChatAudio) ~= "boolean" then
        db.worldChatAudio = def.worldChatAudio
    end
    if type(db.autoScope) ~= "boolean" then
        db.autoScope = def.autoScope
    end
    if not isValidUiScope(db.scope) then
        db.scope = def.scope
    end
    local pref = string.lower(tostring(db.preferredPreset or ""))
    if not isValidPreset(pref) then
        pref = def.preferredPreset
    end
    db.preferredPreset = pref
    if not isSafeProfileKey(db.voiceProfile) then
        db.voiceProfile = def.voiceProfile
    end
    local sttAct = string.lower(tostring(db.sttAction or ""))
    if not isValidSttAction(sttAct) then
        sttAct = def.sttAction
    end
    db.sttAction = sttAct
    local sttLangMode = string.lower(tostring(db.sttLangMode or ""))
    if not isValidSttLangMode(sttLangMode) then
        sttLangMode = def.sttLangMode
    end
    db.sttLangMode = sttLangMode
    local voiceMode = string.lower(tostring(db.voiceMode or ""))
    if not isValidVoiceMode(voiceMode) then
        voiceMode = def.voiceMode
    end
    db.voiceMode = voiceMode
    if type(db.hideBotChat) ~= "boolean" then
        db.hideBotChat = def.hideBotChat
    end
    if type(db.showMySpokenText) ~= "boolean" then
        db.showMySpokenText = def.showMySpokenText
    end
    if type(db.proxHumanVoices) ~= "boolean" then
        db.proxHumanVoices = def.proxHumanVoices
    end
    if type(db.proxHumanVoicesCustom) ~= "boolean" then
        db.proxHumanVoicesCustom = def.proxHumanVoicesCustom
    end
    if type(db.spatialCustom) ~= "boolean" then
        db.spatialCustom = def.spatialCustom
    end
    local sMax = tonumber(db.spatialMaxRange)
    if sMax == nil then sMax = def.spatialMaxRange end
    sMax = math.floor(sMax + 0.5)
    if sMax < 8 then sMax = 8 elseif sMax > 100 then sMax = 100 end
    db.spatialMaxRange = sMax
    local sMin = tonumber(db.spatialMinRange)
    if sMin == nil then sMin = def.spatialMinRange end
    sMin = math.floor(sMin + 0.5)
    if sMin < 1 then sMin = 1 elseif sMin > sMax then sMin = sMax end
    db.spatialMinRange = sMin
    local sHear = tonumber(db.botsHearRadius)
    if sHear == nil then sHear = def.botsHearRadius end
    sHear = math.floor(sHear + 0.5)
    if sHear < 1 then sHear = 1 elseif sHear > 100 then sHear = 100 end
    db.botsHearRadius = sHear
    if type(db.spatialStereoPan) ~= "boolean" then
        db.spatialStereoPan = def.spatialStereoPan
    end
    if type(db.spatialIncludeParty) ~= "boolean" then
        db.spatialIncludeParty = def.spatialIncludeParty
    end
    if type(db.showSpeakingIndicators) ~= "boolean" then
        db.showSpeakingIndicators = def.showSpeakingIndicators
    end
    if type(db.showSelfSpeakingIndicator) ~= "boolean" then
        db.showSelfSpeakingIndicator = def.showSelfSpeakingIndicator
    end
    if type(db.showOverheadSpeakingIndicators) ~= "boolean" then
        db.showOverheadSpeakingIndicators = def.showOverheadSpeakingIndicators
    end
    if type(db.partyVoiceEnabled) ~= "boolean" then
        db.partyVoiceEnabled = def.partyVoiceEnabled
    end
    if type(db.selfVoiceEnabled) ~= "boolean" then
        db.selfVoiceEnabled = def.selfVoiceEnabled
    end
    if type(db.panelPoint) ~= "string" then
        db.panelPoint = nil
    end
    if type(db.panelRelPoint) ~= "string" then
        db.panelRelPoint = nil
    end
    if type(db.panelX) ~= "number" then
        db.panelX = 0
    end
    if type(db.panelY) ~= "number" then
        db.panelY = 0
    end
    local angle = tonumber(db.minimapAngle)
    if angle == nil then
        angle = def.minimapAngle
    end
    angle = math.mod(angle, 360)
    if angle < 0 then
        angle = angle + 360
    end
    db.minimapAngle = angle
    if type(db.minimapHide) ~= "boolean" then
        db.minimapHide = def.minimapHide
    end
    if type(db.debug) ~= "boolean" then
        db.debug = def.debug
    end
    if type(db.subtitlesEnabled) ~= "boolean" then
        db.subtitlesEnabled = def.subtitlesEnabled
    end
    if type(db.selfSubtitlesEnabled) ~= "boolean" then
        db.selfSubtitlesEnabled = def.selfSubtitlesEnabled
    end
    if type(db.chatSubtitlesEnabled) ~= "boolean" then
        db.chatSubtitlesEnabled = def.chatSubtitlesEnabled
    end
    if type(db.multiSubtitlesEnabled) ~= "boolean" then
        db.multiSubtitlesEnabled = def.multiSubtitlesEnabled
    end
    if type(db.subtitlesLocked) ~= "boolean" then
        db.subtitlesLocked = def.subtitlesLocked
    end
    if type(db.subtitlePoint) ~= "string" then
        db.subtitlePoint = nil
    end
    if type(db.subtitleRelPoint) ~= "string" then
        db.subtitleRelPoint = nil
    end
    if type(db.subtitleX) ~= "number" then
        db.subtitleX = def.subtitleX
    end
    if type(db.subtitleY) ~= "number" then
        db.subtitleY = def.subtitleY
    end
    if type(db.subtitleWidth) ~= "number" then
        db.subtitleWidth = def.subtitleWidth
    else
        local w = math.floor(db.subtitleWidth + 0.5)
        if w < 260 then
            w = 260
        elseif w > 1000 then
            w = 1000
        end
        db.subtitleWidth = w
    end
    if type(db.subtitleHeight) ~= "number" then
        db.subtitleHeight = def.subtitleHeight
    else
        local h = math.floor(db.subtitleHeight + 0.5)
        if h <= 0 then
            h = 0
        elseif h < 48 then
            h = 48
        elseif h > 360 then
            h = 360
        end
        db.subtitleHeight = h
    end
    if type(db.subtitleFontSize) ~= "number" then
        db.subtitleFontSize = def.subtitleFontSize
    else
        local fs = math.floor(db.subtitleFontSize + 0.5)
        if fs < 10 then
            fs = 10
        elseif fs > 24 then
            fs = 24
        end
        db.subtitleFontSize = fs
    end
    if type(db.mutedSpeakers) ~= "table" then
        db.mutedSpeakers = {}
    end
    self.db = db
    return db
end

local function makeLabel(parent, text, template, x, y, width, height)
    local fs = parent:CreateFontString(nil, "OVERLAY", template or "GameFontNormal")
    fs:SetPoint("TOPLEFT", parent, "TOPLEFT", x, y)
    if width ~= nil then
        fs:SetWidth(width)
    end
    if height ~= nil then
        fs:SetHeight(height)
    end
    fs:SetJustifyH("LEFT")
    fs:SetJustifyV("TOP")
    fs:SetText(text or "")
    return fs
end

local function makeCard(parent, titleText, x, y, width, height)
    local card = CreateFrame("Frame", nil, parent)
    card:SetPoint("TOPLEFT", parent, "TOPLEFT", x, y)
    card:SetWidth(width)
    card:SetHeight(height)
    card:SetBackdrop({
        bgFile = "Interface\\Tooltips\\UI-Tooltip-Background",
        edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
        tile = true,
        tileSize = 12,
        edgeSize = 12,
        insets = { left = 3, right = 3, top = 3, bottom = 3 },
    })
    card:SetBackdropColor(0.06, 0.07, 0.1, 0.92)
    card:SetBackdropBorderColor(0.45, 0.42, 0.25, 0.9)
    if titleText ~= nil and titleText ~= "" then
        local heading = card:CreateFontString(nil, "OVERLAY", "GameFontNormal")
        heading:SetPoint("TOPLEFT", card, "TOPLEFT", 12, -10)
        heading:SetText(titleText)
        heading:SetTextColor(0.95, 0.84, 0.42)
        card.heading = heading
    end
    return card
end

local function makeButton(parent, text, x, y, width, height, handler)
    local button = CreateFrame("Button", nil, parent, "UIPanelButtonTemplate")
    button:SetWidth(width)
    button:SetHeight(height or 22)
    button:SetPoint("TOPLEFT", parent, "TOPLEFT", x, y)
    button:SetText(text or "")
    button:SetScript("OnClick", function()
        if handler ~= nil then
            handler()
        end
    end)
    return button
end

local function makeSegmentButton(parent, text, x, y, width, height, handler)
    local btn = CreateFrame("Button", nil, parent)
    btn:SetPoint("TOPLEFT", parent, "TOPLEFT", x, y)
    btn:SetWidth(width)
    btn:SetHeight(height or 22)
    btn:SetBackdrop({
        bgFile = "Interface\\Tooltips\\UI-Tooltip-Background",
        edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
        tile = true,
        tileSize = 8,
        edgeSize = 8,
        insets = { left = 2, right = 2, top = 2, bottom = 2 },
    })
    btn:SetBackdropColor(0.08, 0.09, 0.12, 0.85)
    btn:SetBackdropBorderColor(0.35, 0.35, 0.4, 0.85)
    local lbl = btn:CreateFontString(nil, "OVERLAY", "GameFontNormalSmall")
    lbl:SetPoint("CENTER", btn, "CENTER", 0, 0)
    lbl:SetJustifyH("CENTER")
    lbl:SetText(text or "")
    btn.label = lbl
    btn:SetScript("OnClick", function()
        if handler ~= nil then
            handler()
        end
    end)
    return btn
end

local function setSegmentButtonState(btn, text, active, enabled)
    if btn == nil then
        return
    end
    if btn.label ~= nil and text ~= nil then
        btn.label:SetText(text)
    end
    if not enabled then
        btn:Disable()
        btn:SetAlpha(0.45)
        btn:SetBackdropColor(0.06, 0.07, 0.09, 0.7)
        btn:SetBackdropBorderColor(0.25, 0.25, 0.28, 0.65)
        if btn.label ~= nil then
            btn.label:SetTextColor(0.5, 0.52, 0.55)
        end
        return
    end
    btn:Enable()
    btn:SetAlpha(1)
    if active then
        btn:SetBackdropColor(0.22, 0.2, 0.1, 0.98)
        btn:SetBackdropBorderColor(0.95, 0.82, 0.35, 1)
        if btn.label ~= nil then
            btn.label:SetTextColor(1, 0.92, 0.5)
        end
    else
        btn:SetBackdropColor(0.08, 0.09, 0.12, 0.85)
        btn:SetBackdropBorderColor(0.35, 0.35, 0.4, 0.85)
        if btn.label ~= nil then
            btn.label:SetTextColor(0.78, 0.8, 0.84)
        end
    end
end

local function makeBadge(parent, x, y, width, height)
    local badge = CreateFrame("Frame", nil, parent)
    badge:SetPoint("TOPLEFT", parent, "TOPLEFT", x, y)
    badge:SetWidth(width)
    badge:SetHeight(height)
    badge:SetBackdrop({
        bgFile = "Interface\\Tooltips\\UI-Tooltip-Background",
        edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
        tile = true,
        tileSize = 8,
        edgeSize = 8,
        insets = { left = 1, right = 1, top = 1, bottom = 1 },
    })
    badge:SetBackdropColor(0.08, 0.08, 0.1, 0.95)
    local fs = badge:CreateFontString(nil, "OVERLAY", "GameFontNormalSmall")
    fs:SetPoint("CENTER", badge, "CENTER", 0, 0)
    fs:SetJustifyH("CENTER")
    fs:SetText("")
    badge.text = fs
    return badge
end

local function setBadge(badge, text, r, g, b)
    if badge == nil or badge.text == nil then
        return
    end
    badge.text:SetText(text or "")
    badge.text:SetTextColor(r or 0.85, g or 0.85, b or 0.85)
    badge:SetBackdropBorderColor(r or 0.6, g or 0.6, b or 0.6, 1)
end

local function makeCheckBox(parent, x, y, labelText, labelWidth, onChange, labelTemplate)
    local cb = CreateFrame("CheckButton", nil, parent)
    cb:SetWidth(22)
    cb:SetHeight(22)
    cb:SetPoint("TOPLEFT", parent, "TOPLEFT", x, y)
    cb:SetNormalTexture("Interface\\Buttons\\UI-CheckBox-Up")
    cb:SetPushedTexture("Interface\\Buttons\\UI-CheckBox-Down")
    cb:SetHighlightTexture("Interface\\Buttons\\UI-CheckBox-Highlight")
    cb:SetCheckedTexture("Interface\\Buttons\\UI-CheckBox-Check")
    local label = cb:CreateFontString(nil, "OVERLAY", labelTemplate or "GameFontHighlight")
    label:SetPoint("LEFT", cb, "RIGHT", 4, 0)
    label:SetJustifyH("LEFT")
    label:SetText(labelText or "")
    if labelWidth ~= nil then
        label:SetWidth(labelWidth)
    end
    cb.label = label
    cb:SetScript("OnClick", function()
        local checked = this:GetChecked() and true or false
        if onChange ~= nil then
            onChange(checked)
        end
    end)
    return cb
end

local function makeSlider(parent, x, y, width, minVal, maxVal, step, onChanged)
    local slider = CreateFrame("Slider", nil, parent)
    slider:SetPoint("TOPLEFT", parent, "TOPLEFT", x, y)
    slider:SetWidth(width)
    slider:SetHeight(16)
    slider:SetOrientation("HORIZONTAL")
    slider:SetMinMaxValues(minVal, maxVal)
    slider:SetValueStep(step)
    slider:SetValue(minVal)
    slider:SetThumbTexture("Interface\\Buttons\\UI-ScrollBar-Knob")
    slider:SetBackdrop({
        bgFile = "Interface\\Tooltips\\UI-Tooltip-Background",
        edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
        tile = true,
        tileSize = 8,
        edgeSize = 8,
        insets = { left = 1, right = 1, top = 1, bottom = 1 },
    })
    slider:SetBackdropColor(0.1, 0.1, 0.1, 0.75)
    slider:SetScript("OnValueChanged", function()
        local value = this:GetValue()
        if value ~= nil and onChanged ~= nil then
            onChanged(value)
        end
    end)
    return slider
end

function UI:SaveWindowPosition()
    if self.panel == nil or self.db == nil then
        return
    end
    local point, _, relPoint, x, y = self.panel:GetPoint(1)
    if type(point) == "string" and type(relPoint) == "string" and type(x) == "number" and type(y) == "number" then
        self.db.panelPoint = point
        self.db.panelRelPoint = relPoint
        self.db.panelX = x
        self.db.panelY = y
    end
end

function UI:RestoreWindowPosition()
    if self.panel == nil then
        return
    end
    self.panel:ClearAllPoints()
    if self.db.panelPoint ~= nil and self.db.panelRelPoint ~= nil then
        local ok = pcall(
            self.panel.SetPoint,
            self.panel,
            self.db.panelPoint,
            UIParent,
            self.db.panelRelPoint,
            self.db.panelX or 0,
            self.db.panelY or 0
        )
        if ok then
            return
        end
    end
    self.panel:SetPoint("CENTER", UIParent, "CENTER", 0, 0)
end

function UI:SelectTab(tabIndex)
    local idx = tonumber(tabIndex) or 1
    if idx < 1 or idx > 4 then
        idx = 1
    end
    self.activeTab = idx
    if self.tabPages ~= nil then
        for i = 1, table.getn(self.tabPages) do
            if i == idx then
                self.tabPages[i]:Show()
            else
                self.tabPages[i]:Hide()
            end
        end
    end
    if self.tabButtons ~= nil then
        for i = 1, table.getn(self.tabButtons) do
            local btn = self.tabButtons[i]
            if i == idx then
                btn:SetBackdropColor(0.22, 0.2, 0.1, 0.98)
                btn:SetBackdropBorderColor(0.95, 0.82, 0.35, 1)
                if btn.label ~= nil then
                    btn.label:SetTextColor(1, 0.92, 0.5)
                end
            else
                btn:SetBackdropColor(0.08, 0.09, 0.12, 0.85)
                btn:SetBackdropBorderColor(0.35, 0.35, 0.4, 0.85)
                if btn.label ~= nil then
                    btn.label:SetTextColor(0.78, 0.8, 0.84)
                end
            end
        end
    end
end

function UI:BuildPanel()
    if self.panel ~= nil then
        return self.panel
    end
    if self.db == nil then
        self:InitDB()
    end

    local panel = TwowVoiceFrame
    if panel == nil then
        panel = CreateFrame("Frame", "TwowVoiceFrame", UIParent)
        panel:SetPoint("CENTER", UIParent, "CENTER", 0, 0)
    end
    panel:SetWidth(640)
    panel:SetHeight(586)
    panel:SetBackdrop({
        bgFile = "Interface\\DialogFrame\\UI-DialogBox-Background",
        edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
        tile = true,
        tileSize = 16,
        edgeSize = 16,
        insets = { left = 4, right = 4, top = 4, bottom = 4 },
    })
    panel:SetBackdropColor(0.03, 0.04, 0.06, 0.97)
    panel:SetBackdropBorderColor(0.82, 0.72, 0.28, 1)
    panel:SetMovable(true)
    panel:EnableMouse(true)
    panel:RegisterForDrag("LeftButton")
    panel:SetClampedToScreen(true)
    panel:SetScript("OnDragStart", function()
        this:StartMoving()
    end)
    panel:SetScript("OnDragStop", function()
        this:StopMovingOrSizing()
        UI:SaveWindowPosition()
    end)

    if UIParent ~= nil and UIParent.GetWidth ~= nil and UIParent.GetHeight ~= nil then
        local screenWidth = UIParent:GetWidth()
        local screenHeight = UIParent:GetHeight()
        if screenWidth == nil or screenWidth <= 0 then
            screenWidth = 1024
        end
        if screenHeight == nil or screenHeight <= 0 then
            screenHeight = 768
        end
        local scaleW = (screenWidth - 32) / 640
        local scaleH = (screenHeight - 32) / 586
        local scale = math.min(1, scaleW, scaleH)
        if scale > 0 and scale < 1 then
            panel:SetScale(scale)
        end
    end

    local title = TwowVoiceFrameTitle
    if title == nil then
        title = panel:CreateFontString("TwowVoiceFrameTitle", "ARTWORK", "GameFontNormalLarge")
    end
    title:ClearAllPoints()
    title:SetPoint("TOPLEFT", panel, "TOPLEFT", 24, -18)
    title:SetText("Twow Voice")
    title:SetTextColor(0.96, 0.86, 0.42)

    local content = TwowVoiceContent
    if content == nil then
        content = CreateFrame("Frame", "TwowVoiceContent", panel)
    end
    content:ClearAllPoints()
    content:SetWidth(616)
    content:SetHeight(532)
    content:SetPoint("TOPLEFT", panel, "TOPLEFT", 12, -44)

    local closeButton = CreateFrame("Button", nil, panel, "UIPanelCloseButton")
    closeButton:SetPoint("TOPRIGHT", panel, "TOPRIGHT", -6, -6)
    closeButton:SetScript("OnClick", function()
        UI:Hide()
    end)

    if type(UISpecialFrames) == "table" then
        local found = false
        for i = 1, table.getn(UISpecialFrames) do
            if UISpecialFrames[i] == "TwowVoiceFrame" then
                found = true
            end
        end
        if not found then
            table.insert(UISpecialFrames, "TwowVoiceFrame")
        end
    end

    self.panel = panel
    self.content = content

    -- Header status pills & banner
    self.fallbackBadge = makeBadge(content, 0, 0, 128, 22)
    self.lockBadge = makeBadge(content, 134, 0, 138, 22)
    self.pttBadge = makeBadge(content, 278, 0, 118, 22)
    self.fallbackText = makeLabel(content, "Awaiting server capabilities.", "GameFontHighlightSmall", 404, 0, 212, 26)

    -- Tab buttons
    self.tabButtons = {}
    self.tabPages = {}
    local tabTitles = { "Voice & PTT", "Policy & Cloud", "Proximity", "Diagnostics" }
    for t = 1, 4 do
        local tabIndex = t
        local btn = CreateFrame("Button", nil, content)
        btn:SetPoint("TOPLEFT", content, "TOPLEFT", (t - 1) * 154, -30)
        btn:SetWidth(148)
        btn:SetHeight(24)
        btn:SetBackdrop({
            bgFile = "Interface\\Tooltips\\UI-Tooltip-Background",
            edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
            tile = true,
            tileSize = 8,
            edgeSize = 8,
            insets = { left = 2, right = 2, top = 2, bottom = 2 },
        })
        local lbl = btn:CreateFontString(nil, "OVERLAY", "GameFontNormalSmall")
        lbl:SetPoint("CENTER", btn, "CENTER", 0, 0)
        lbl:SetText(tabTitles[t])
        btn.label = lbl
        btn:SetScript("OnClick", function()
            UI:SelectTab(tabIndex)
        end)
        self.tabButtons[t] = btn

        local page = CreateFrame("Frame", nil, content)
        page:SetPoint("TOPLEFT", content, "TOPLEFT", 0, -60)
        page:SetWidth(616)
        page:SetHeight(416)
        self.tabPages[t] = page
    end

    -- =====================================================================
    -- TAB 1: Voice & PTT
    -- =====================================================================
    local tab1 = self.tabPages[1]
    local pttCard = makeCard(tab1, "Push-to-Talk & Mic", 0, 0, 302, 380)

    local pttHold = makeButton(pttCard, "Hold to Talk (PTT)", 12, -32, 174, 28, nil)
    pttHold:SetScript("OnMouseDown", function()
        UI:SetPtt(true)
    end)
    pttHold:SetScript("OnMouseUp", function()
        UI:SetPtt(false)
    end)
    self.pttHoldButton = pttHold

    self.pttToggleButton = makeButton(pttCard, "Toggle PTT", 192, -32, 98, 28, function()
        UI:TogglePtt()
    end)

    self.micLabel = makeLabel(pttCard, "Mic: checking", "GameFontHighlightSmall", 12, -64, 278, 14)
    self.pttLabel = makeLabel(pttCard, "PTT: checking", "GameFontHighlightSmall", 12, -80, 278, 14)
    local pttHint = makeLabel(
        pttCard,
        "Keybind: ESC -> Key Bindings -> Twow Voice (or /twv ptt). Native bridge owns mic capture.",
        "GameFontNormalSmall",
        12,
        -96,
        278,
        26
    )
    pttHint:SetTextColor(0.68, 0.72, 0.76)

    makeLabel(pttCard, "Voice Mode (Who Hears You)", "GameFontNormal", 12, -126, 278, 14)
    self.voiceModeButton = makeButton(pttCard, "Mode: Players + Bots", 12, -142, 190, 22, function()
        UI:CycleVoiceMode()
    end)
    self.voiceModeHelpLabel = makeLabel(
        pttCard,
        UI.VOICE_MODE_HELP.players,
        "GameFontNormalSmall",
        12,
        -165,
        278,
        26
    )
    self.voiceModeHelpLabel:SetTextColor(0.78, 0.86, 0.92)
    self.hideBotChatCheck = makeCheckBox(
        pttCard,
        12,
        -191,
        "Hide bot/NPC reply chat (proximity voice only)",
        248,
        function(checked)
            if UI.suppressEvents then
                return
            end
            UI:SetHideBotChat(checked)
        end,
        "GameFontNormalSmall"
    )
    self.showMySpokenTextCheck = makeCheckBox(
        pttCard,
        12,
        -211,
        "Show my spoken text in chat (local, no double reply)",
        248,
        function(checked)
            if UI.suppressEvents then
                return
            end
            UI:SetShowMySpokenText(checked)
        end,
        "GameFontNormalSmall"
    )
    self.voiceModeStatusLabel = makeLabel(
        pttCard,
        "Requested: Players + Bots | Effective: Players Only (awaiting_caps)",
        "GameFontHighlightSmall",
        12,
        -236,
        278,
        22
    )
    self.voiceModeStatusLabel:SetTextColor(0.75, 0.88, 0.96)

    self.sttActionLabel = makeLabel(pttCard, "Speech action: Auto (Active Chat - Say / Party)", "GameFontHighlightSmall", 12, -264, 278, 14)
    self.lastHeardLabel = makeLabel(pttCard, "Last heard: None yet", "GameFontHighlightSmall", 12, -282, 278, 18)
    self.lastHeardLabel:SetTextColor(0.75, 0.88, 0.96)

    makeLabel(pttCard, "Proximity Voice (Players <= 40 yd)", "GameFontNormal", 12, -308, 278, 14)
    self.proxOptInBtn = makeButton(pttCard, "Proximity Opt-In", 12, -324, 134, 22, function()
        UI:SendProximityOptIn(true)
    end)
    self.proxOptOutBtn = makeButton(pttCard, "Proximity Opt-Out", 154, -324, 136, 22, function()
        UI:SendProximityOptIn(false)
    end)
    local proxNote = makeLabel(
        pttCard,
        "Proximity starts off for privacy. Runs .voice optin on|off.",
        "GameFontNormalSmall",
        12,
        -350,
        278,
        24
    )
    proxNote:SetTextColor(0.68, 0.72, 0.76)

    local audioCard = makeCard(tab1, "Audio, Channel & Subtitles", 314, 0, 302, 414)
    self.muteCheck = makeCheckBox(audioCard, 12, -32, "Mute voice playback", 250, function(checked)
        if UI.suppressEvents then
            return
        end
        UI:SetMuted(checked)
    end)
    self.muteWhenMinimizedCheck = makeCheckBox(
        audioCard,
        12,
        -50,
        "Stop voice when game is minimized",
        250,
        function(checked)
            if UI.suppressEvents then
                return
            end
            UI:SetMuteWhenMinimized(checked)
        end,
        "GameFontNormalSmall"
    )
    self.fullDuplexCheck = makeCheckBox(
        audioCard,
        12,
        -68,
        "Keep voices playing while talking (headset)",
        250,
        function(checked)
            if UI.suppressEvents then
                return
            end
            UI:SetFullDuplex(checked)
        end,
        "GameFontNormalSmall"
    )
    self.volumeLabel = makeLabel(audioCard, "Volume: 100%", "GameFontHighlight", 12, -90, 278, 16)
    self.volumeSlider = makeSlider(audioCard, 12, -110, 270, 0, 100, 1, function(value)
        if UI.suppressEvents then
            return
        end
        UI:SetVolume(value)
    end)
    self.audioNote = makeLabel(
        audioCard,
        "Party plays at full loudness. /say fades with distance.",
        "GameFontNormalSmall",
        12,
        -128,
        278,
        18
    )
    self.audioNote:SetTextColor(0.68, 0.72, 0.76)

    makeLabel(audioCard, "Channel & Target", "GameFontNormal", 12, -150, 278, 16)
    self.autoScopeCheck = makeCheckBox(
        audioCard,
        12,
        -168,
        "Auto-follow chat box (/say, /party, ...)",
        256,
        function(checked)
            if UI.suppressEvents then
                return
            end
            UI:SetAutoScope(checked)
        end,
        "GameFontNormalSmall"
    )
    self.scopeLabel = makeLabel(audioCard, "Channel: Auto", "GameFontHighlight", 12, -188, 200, 18)
    self.scopeButton = makeButton(audioCard, "Next", 216, -184, 72, 22, function()
        UI:CycleScope()
    end)
    self.targetLabel = makeLabel(audioCard, "Target: None", "GameFontHighlightSmall", 12, -208, 278, 16)

    makeLabel(audioCard, "Speaker Voice", "GameFontNormal", 12, -228, 278, 16)
    self.profileLabel = makeLabel(audioCard, "Voice: auto (by race)", "GameFontHighlight", 12, -246, 200, 18)
    self.profileButton = makeButton(audioCard, "Next", 216, -242, 72, 22, function()
        UI:CycleProfile()
    end)
    self.proxHumanVoicesCheck = makeCheckBox(
        audioCard,
        12,
        -266,
        "Human voices only (proximity / PTT replies)",
        248,
        function(checked)
            if UI.suppressEvents then
                return
            end
            UI:SetProxHumanVoices(checked)
        end,
        "GameFontNormalSmall"
    )
    self.proxHumanVoicesCheck:SetScript("OnEnter", function()
        if GameTooltip == nil then
            return
        end
        GameTooltip:SetOwner(this, "ANCHOR_RIGHT")
        GameTooltip:ClearLines()
        GameTooltip:AddLine("Human Voices Only", 1, 0.85, 0.4)
        if UI.serverProxHuman ~= nil and UI.serverProxHuman.forcedGlobal then
            GameTooltip:AddLine("Forced ON globally by server (ForceHumanVoices=1).", 1, 0.65, 0.35, 1)
        elseif not P.IsHumanVoiceProximitySupported() then
            GameTooltip:AddLine("Server does not advertise policy bit 0x8000.", 0.8, 0.8, 0.8, 1)
        elseif UI.db ~= nil and UI.db.voiceMode == "players" then
            GameTooltip:AddLine("Only applies in Players + Bots or Bots Only mode.", 0.8, 0.8, 0.8, 1)
        else
            GameTooltip:AddLine("Routes proximity and PTT bot replies through human-voice-only selection.", 0.9, 0.9, 0.9, 1)
        end
        GameTooltip:Show()
    end)
    self.proxHumanVoicesCheck:SetScript("OnLeave", function()
        if GameTooltip ~= nil then
            GameTooltip:Hide()
        end
    end)

    makeLabel(audioCard, "Subtitles", "GameFontNormal", 12, -292, 92, 16)
    self.subtitleFontLabel = makeLabel(audioCard, "Font: 12", "GameFontHighlightSmall", 120, -292, 86, 16)
    self.subtitleFontDecBtn = makeButton(audioCard, "-", 212, -288, 34, 20, function()
        local cur = (UI.db ~= nil and UI.db.subtitleFontSize) or 12
        UI:SetSubtitleFontSize(cur - 1)
    end)
    self.subtitleFontIncBtn = makeButton(audioCard, "+", 250, -288, 34, 20, function()
        local cur = (UI.db ~= nil and UI.db.subtitleFontSize) or 12
        UI:SetSubtitleFontSize(cur + 1)
    end)
    self.subtitlesEnabledCheck = makeCheckBox(
        audioCard,
        12,
        -310,
        "Live subtitles (all voices)",
        256,
        function(checked)
            if UI.suppressEvents then
                return
            end
            UI:SetSubtitlesEnabled(checked)
        end,
        "GameFontNormalSmall"
    )
    self.selfSubtitlesEnabledCheck = makeCheckBox(
        audioCard,
        12,
        -328,
        "Show my subtitles (typed & PTT/STT)",
        256,
        function(checked)
            if UI.suppressEvents then
                return
            end
            UI:SetSelfSubtitlesEnabled(checked)
        end,
        "GameFontNormalSmall"
    )
    self.chatSubtitlesEnabledCheck = makeCheckBox(
        audioCard,
        12,
        -346,
        "Show normal chat subtitles",
        256,
        function(checked)
            if UI.suppressEvents then
                return
            end
            UI:SetChatSubtitlesEnabled(checked)
        end,
        "GameFontNormalSmall"
    )
    self.multiSubtitlesEnabledCheck = makeCheckBox(
        audioCard,
        12,
        -364,
        "Stack multiple speakers (up to 4)",
        256,
        function(checked)
            if UI.suppressEvents then
                return
            end
            UI:SetMultiSubtitlesEnabled(checked)
        end,
        "GameFontNormalSmall"
    )
    self.subtitlesLockedCheck = makeCheckBox(
        audioCard,
        12,
        -382,
        "Lock subtitle window (hide resize grip)",
        256,
        function(checked)
            if UI.suppressEvents then
                return
            end
            UI:SetSubtitlesLocked(checked)
        end,
        "GameFontNormalSmall"
    )

    -- =====================================================================
    -- TAB 2: Policy & Cloud
    -- =====================================================================
    local tab2 = self.tabPages[2]
    local policyCard = makeCard(tab2, "Mode and Server Policy", 0, 0, 302, 380)
    self.effectiveLabel = makeLabel(policyCard, "Effective mode: Hybrid", "GameFontHighlight", 12, -36, 278, 22)
    self.preferredButton = makeButton(policyCard, "Mode: Hybrid", 12, -62, 160, 22, function()
        UI:OnPreferredModeClick()
    end)
    self.helloButton = makeButton(policyCard, "Request Handshake", 12, -92, 160, 22, function()
        UI:SendHello()
    end)

    makeLabel(policyCard, "Model Availability", "GameFontNormal", 12, -134, 278, 16)
    self.sttLabel = makeLabel(policyCard, "STT: checking", "GameFontHighlightSmall", 12, -156, 278, 18)
    self.ttsLabel = makeLabel(policyCard, "TTS: checking", "GameFontHighlightSmall", 12, -180, 278, 18)
    self.proxLabel = makeLabel(policyCard, "Proximity: checking", "GameFontHighlightSmall", 12, -204, 278, 18)

    local coexistenceNote = makeLabel(
        policyCard,
        "Lua cannot open the microphone or sockets. Text fallback activates automatically whenever bridge/models are unavailable.",
        "GameFontNormalSmall",
        12,
        -240,
        278,
        48
    )
    coexistenceNote:SetTextColor(0.68, 0.72, 0.76)

    local cloudCard = makeCard(tab2, "Cloud Audio Consent", 314, 0, 302, 380)
    self.consentCheck = makeCheckBox(cloudCard, 12, -34, "Allow cloud audio (opt-in)", 256, function(checked)
        if UI.suppressEvents then
            return
        end
        UI:SetCloudConsent(checked)
    end)
    self.consentStatus = makeLabel(cloudCard, "Server requires opt-in: unknown | You: opted out", "GameFontHighlightSmall", 12, -64, 278, 20)
    self.consentNote = makeLabel(
        cloudCard,
        "Off by default. Server policy may require opt-in. Cloud audio never falls back silently to a paid provider.",
        "GameFontNormalSmall",
        12,
        -90,
        278,
        42
    )
    self.consentNote:SetTextColor(0.68, 0.72, 0.76)

    makeLabel(cloudCard, "Spoken Command Confirmation", "GameFontNormal", 12, -148, 278, 16)
    self.promptStatusLabel = makeLabel(cloudCard, "Pending prompt: none", "GameFontHighlightSmall", 12, -170, 278, 24)
    self.confirmPromptBtn = makeButton(cloudCard, "Confirm", 12, -200, 130, 22, function()
        UI:RespondToPendingPrompt(true)
    end)
    self.declinePromptBtn = makeButton(cloudCard, "Decline", 150, -200, 130, 22, function()
        UI:RespondToPendingPrompt(false)
    end)

    -- =====================================================================
    -- TAB 3: Diagnostics
    -- =====================================================================
    local tab3 = self.tabPages[3]
    local proxRangeCard = makeCard(tab3, "Distance & Live Hearing", 0, 0, 302, 380)
    self.spatialMinLabel = makeLabel(proxRangeCard, "Full-volume distance: 8 yd", "GameFontHighlight", 12, -34, 278, 16)
    self.spatialMinSlider = makeSlider(proxRangeCard, 12, -56, 270, 1, 40, 1, function(value)
        if UI.suppressEvents then
            return
        end
        UI:SetSpatialMinRange(value)
    end)
    self.spatialMaxLabel = makeLabel(proxRangeCard, "Max hear distance: 40 yd", "GameFontHighlight", 12, -92, 278, 16)
    self.spatialMaxSlider = makeSlider(proxRangeCard, 12, -114, 270, 8, 100, 1, function(value)
        if UI.suppressEvents then
            return
        end
        UI:SetSpatialMaxRange(value)
    end)
    self.botsHearLabel = makeLabel(proxRangeCard, "Bot hearing radius: 40 yd", "GameFontHighlight", 12, -150, 278, 16)
    self.botsHearSlider = makeSlider(proxRangeCard, 12, -172, 270, 5, 100, 1, function(value)
        if UI.suppressEvents then
            return
        end
        UI:SetBotsHearRadius(value)
    end)
    self.stereoPanCheck = makeCheckBox(
        proxRangeCard,
        12,
        -214,
        "Stereo panning (left/right direction)",
        256,
        function(checked)
            if UI.suppressEvents then
                return
            end
            UI:SetSpatialStereoPan(checked)
        end
    )
    self.includePartySpatialCheck = makeCheckBox(
        proxRangeCard,
        12,
        -240,
        "Spatialize party bot/NPC voices",
        256,
        function(checked)
            if UI.suppressEvents then
                return
            end
            UI:SetSpatialIncludeParty(checked)
        end
    )
    self.sttLangHeader = makeLabel(proxRangeCard, "Speech Language (STT)", "GameFontNormalSmall", 12, -264, 278, 14)
    self.sttLangPrimaryBtn = makeSegmentButton(proxRangeCard, "EN", 12, -280, 88, 22, function()
        UI:SetSttLangMode("primary")
    end)
    self.sttLangPairBtn = makeSegmentButton(proxRangeCard, "EN+EL", 106, -280, 96, 22, function()
        UI:SetSttLangMode("pair")
    end)
    self.sttLangAutoBtn = makeSegmentButton(proxRangeCard, "Auto", 208, -280, 82, 22, function()
        UI:SetSttLangMode("auto")
    end)
    self.sttLangStatusLabel = makeLabel(proxRangeCard, "Mode: Primary (fastest)", "GameFontHighlightSmall", 12, -306, 278, 14)
    local proxRangeNote = makeLabel(
        proxRangeCard,
        "Sliders apply live. Dual/Auto use server .conf languages.",
        "GameFontNormalSmall",
        12,
        -324,
        278,
        24
    )
    proxRangeNote:SetTextColor(0.68, 0.72, 0.76)

    local proxInfoCard = makeCard(tab3, "Server Defaults & Precedence", 314, 0, 302, 380)
    self.proxStatusLabel = makeLabel(proxInfoCard, "Awaiting server defaults...", "GameFontHighlightSmall", 12, -32, 278, 118)
    self.proxResetBtn = makeButton(proxInfoCard, "Reset to Server Defaults", 12, -154, 178, 22, function()
        UI:ResetSpatialPrefsToServer()
    end)
    self.proxSyncBtn = makeButton(proxInfoCard, "Sync Now", 198, -154, 92, 22, function()
        UI:FlushVoicePrefsSync()
    end)
    self.showSpeakingIndicatorsCheck = makeCheckBox(
        proxInfoCard,
        12,
        -182,
        "Target & party speaking icons",
        250,
        function(checked)
            if UI.suppressEvents then
                return
            end
            UI:SetShowSpeakingIndicators(checked)
        end,
        "GameFontNormalSmall"
    )
    self.showSelfSpeakingCheck = makeCheckBox(
        proxInfoCard,
        12,
        -204,
        "Show my speaking icon (PlayerFrame)",
        250,
        function(checked)
            if UI.suppressEvents then
                return
            end
            UI:SetShowSelfSpeakingIndicator(checked)
        end,
        "GameFontNormalSmall"
    )
    self.showOverheadSpeakingCheck = makeCheckBox(
        proxInfoCard,
        12,
        -226,
        "Overhead nameplate icons (nameplates ON)",
        250,
        function(checked)
            if UI.suppressEvents then
                return
            end
            UI:SetShowOverheadSpeakingIndicators(checked)
        end,
        "GameFontNormalSmall"
    )
    self.partyVoiceEnabledCheck = makeCheckBox(
        proxInfoCard,
        12,
        -248,
        "Party chat voice (bots/NPCs)",
        256,
        function(checked)
            if UI.suppressEvents then
                return
            end
            UI:SetPartyVoiceEnabled(checked)
        end,
        "GameFontNormalSmall"
    )
    self.selfVoiceEnabledCheck = makeCheckBox(
        proxInfoCard,
        12,
        -270,
        "Hear my own chat voice",
        256,
        function(checked)
            if UI.suppressEvents then
                return
            end
            UI:SetSelfVoiceEnabled(checked)
        end,
        "GameFontNormalSmall"
    )
    local proxPolicyNote = makeLabel(
        proxInfoCard,
        "Server .conf sets defaults and caps; controls above override per player. Global keys reload via GM .reload config.",
        "GameFontNormalSmall",
        12,
        -296,
        278,
        58
    )
    proxPolicyNote:SetTextColor(0.68, 0.72, 0.76)

    local tab4 = self.tabPages[4]
    local diagCard = makeCard(tab4, "Diagnostics", 0, 0, 616, 380)
    self.diagText = makeLabel(diagCard, "", "GameFontHighlightSmall", 12, -34, 592, 296)
    self.diagChatBtn = makeButton(diagCard, "Print Diagnostics to Chat", 12, -334, 180, 22, function()
        UI:PrintDiagnostics()
    end)
    self.debugToggleBtn = makeButton(diagCard, "Debug Log: OFF", 200, -334, 140, 22, function()
        UI:ToggleDebug()
    end)

    -- Footer controls
    self.refreshButton = makeButton(content, "Refresh", 0, -480, 96, 22, function()
        UI:Refresh()
    end)
    self.resetButton = makeButton(content, "Reset Prefs", 104, -480, 110, 22, function()
        UI:ResetPreferences()
    end)
    self.closeButton = makeButton(content, "Close", 536, -480, 80, 22, function()
        UI:Hide()
    end)
    self.hintText = makeLabel(
        content,
        "/twv help | ptt | mute | voice players|both|bots | scope <name> | profile <key> | diag | minimap",
        "GameFontNormalSmall",
        0,
        -508,
        616,
        14
    )
    self.hintText:SetTextColor(0.65, 0.68, 0.72)

    self:SelectTab(self.activeTab or 1)
    self:RestoreWindowPosition()
    self:Refresh()
    return panel
end

function UI:UpdateMinimapButtonPosition()
    if self.minimapButton == nil or Minimap == nil then
        return
    end
    if self.db == nil then
        self:InitDB()
    end
    local angle = tonumber(self.db.minimapAngle) or 225
    local rad = math.rad(angle)
    local x = math.cos(rad) * 80
    local y = math.sin(rad) * 80
    self.minimapButton:ClearAllPoints()
    self.minimapButton:SetPoint("CENTER", Minimap, "CENTER", x, y)
end

function UI:UpdateMinimapButtonState()
    if self.minimapButton == nil then
        return
    end
    if self.db == nil then
        self:InitDB()
    end
    if self.db.minimapHide then
        self.minimapButton:Hide()
    else
        self.minimapButton:Show()
    end
    if self.minimapIcon ~= nil then
        if C.IsPttActive() then
            self.minimapIcon:SetVertexColor(1, 0.55, 0.25)
        elseif self.db.muted then
            self.minimapIcon:SetVertexColor(0.45, 0.45, 0.45)
        else
            self.minimapIcon:SetVertexColor(1, 1, 1)
        end
    end
end

function UI:SetMinimapHidden(hidden)
    if self.db == nil then
        self:InitDB()
    end
    local nextHide = hidden and true or false
    self.db.minimapHide = nextHide
    self:BuildMinimapButton()
    self:UpdateMinimapButtonState()
    if nextHide then
        self:Chat("Minimap button hidden. Re-enable with /twv minimap show.")
    else
        self:Chat("Minimap button shown.")
    end
end

function UI:BuildMinimapButton()
    if self.minimapButton ~= nil then
        self:UpdateMinimapButtonPosition()
        self:UpdateMinimapButtonState()
        return self.minimapButton
    end
    if Minimap == nil or type(CreateFrame) ~= "function" then
        return nil
    end
    if self.db == nil then
        self:InitDB()
    end

    local btn = TwowVoiceMinimapButton
    if btn == nil then
        btn = CreateFrame("Button", "TwowVoiceMinimapButton", Minimap)
    end
    btn:SetFrameStrata("MEDIUM")
    btn:SetFrameLevel(8)
    btn:SetWidth(31)
    btn:SetHeight(31)
    btn:EnableMouse(true)
    btn:SetMovable(true)
    btn:RegisterForClicks("LeftButtonUp", "RightButtonUp")
    btn:RegisterForDrag("LeftButton")
    btn:SetHighlightTexture("Interface\\Minimap\\UI-Minimap-ZoomButton-Highlight")

    local bg = btn:CreateTexture(nil, "BACKGROUND")
    bg:SetTexture("Interface\\Minimap\\UI-Minimap-Background")
    bg:SetWidth(25)
    bg:SetHeight(25)
    bg:SetPoint("CENTER", btn, "CENTER", 0, 0)
    bg:SetVertexColor(0, 0, 0, 0.75)

    local icon = btn:CreateTexture(nil, "ARTWORK")
    icon:SetTexture(UI.MINIMAP_ICON)
    icon:SetTexCoord(0.08, 0.92, 0.08, 0.92)
    icon:SetWidth(20)
    icon:SetHeight(20)
    icon:SetPoint("CENTER", btn, "CENTER", 0, 0)
    self.minimapIcon = icon

    local border = btn:CreateTexture(nil, "OVERLAY")
    border:SetTexture("Interface\\Minimap\\MiniMap-TrackingBorder")
    border:SetWidth(53)
    border:SetHeight(53)
    border:SetPoint("TOPLEFT", btn, "TOPLEFT", 0, 0)

    btn:SetScript("OnClick", function()
        if arg1 == "RightButton" then
            UI:ToggleMute()
        else
            UI:Toggle()
        end
    end)

    btn:SetScript("OnDragStart", function()
        this:LockHighlight()
        this:SetScript("OnUpdate", function()
            if Minimap == nil or Minimap.GetCenter == nil or type(GetCursorPosition) ~= "function" then
                return
            end
            local cx, cy = Minimap:GetCenter()
            if cx == nil or cy == nil then
                return
            end
            local scale = 1
            if Minimap.GetEffectiveScale ~= nil then
                scale = Minimap:GetEffectiveScale() or 1
            end
            if scale <= 0 then
                scale = 1
            end
            local mx, my = GetCursorPosition()
            local dx = (mx / scale) - cx
            local dy = (my / scale) - cy
            local deg = math.deg(math.atan2(dy, dx))
            if deg < 0 then
                deg = deg + 360
            end
            UI.db.minimapAngle = deg
            UI:UpdateMinimapButtonPosition()
        end)
    end)

    btn:SetScript("OnDragStop", function()
        this:SetScript("OnUpdate", nil)
        this:UnlockHighlight()
    end)

    btn:SetScript("OnEnter", function()
        if GameTooltip == nil then
            return
        end
        GameTooltip:SetOwner(this, "ANCHOR_LEFT")
        GameTooltip:ClearLines()
        GameTooltip:AddLine("Twow Voice", 0.2, 0.85, 1.0)
        local eff = UI:GetFallbackState()
        local preset = eff.policy.effectivePreset or "hybrid"
        local muteState = UI.db.muted and "Muted" or "Active"
        local pttState = C.IsPttActive() and " | PTT: LIVE" or ""
        GameTooltip:AddLine("Mode: " .. tostring(preset) .. " | Audio: " .. muteState .. pttState, 1, 0.9, 0.6)
        if eff.isFallback then
            GameTooltip:AddLine("Status: Text fallback (" .. table.concat(eff.reasons, "; ") .. ")", 1, 0.65, 0.35, 1)
        else
            GameTooltip:AddLine("Status: Voice ready", 0.55, 0.95, 0.6)
        end
        GameTooltip:AddLine("Left-click: Toggle panel", 0.9, 0.9, 0.9)
        GameTooltip:AddLine("Right-click: Mute / Unmute", 0.9, 0.9, 0.9)
        GameTooltip:AddLine("Drag: Move minimap button", 0.75, 0.75, 0.75)
        GameTooltip:Show()
    end)

    btn:SetScript("OnLeave", function()
        if GameTooltip ~= nil then
            GameTooltip:Hide()
        end
    end)

    self.minimapButton = btn
    self:UpdateMinimapButtonPosition()
    self:UpdateMinimapButtonState()
    return btn
end

function UI:GetFallbackState(cachedStatus)
    local policy = P.GetPolicySnapshot()
    local status = cachedStatus
    if status == nil then
        status = getBridgeStatusSafe()
    end
    local diagnostics = C.GetDiagnostics(status)
    local reasons = {}
    local function addReason(text)
        if text ~= nil and text ~= "" then
            table.insert(reasons, text)
        end
    end

    if P.HasPolicyFlag(P.POLICY_TEXT_ONLY) then
        addReason("server forces text-only mode")
    end
    if P.HasPolicyFlag(P.POLICY_MAINTENANCE) then
        addReason("server maintenance mode")
    end
    if policy.protocolMismatch then
        addReason("protocol mismatch - fail closed")
    elseif not policy.capsReceived then
        addReason("awaiting server CAPS frame")
    end
    local preset = policy.effectivePreset or "hybrid"
    if policy.capsReceived then
        if preset == "cloud" then
            if P.HasPolicyFlag(P.POLICY_CLOUD_DISABLED) then
                addReason("cloud audio disabled by server policy")
            end
            if policy.cloudOptInRequired and not self.db.cloudConsent then
                addReason("cloud consent opt-in required")
            end
        elseif preset == "custom" then
            if policy.cloudOptInRequired and not self.db.cloudConsent then
                addReason("cloud consent opt-in required for cloud providers")
            end
        end
        if P.HasPolicyFlag(P.POLICY_STT_DISABLED) and P.HasPolicyFlag(P.POLICY_TTS_DISABLED) then
            addReason("STT and TTS disabled by server policy")
        end
    end

    if not diagnostics.nativeBridgeAvailable then
        addReason("native bridge unavailable (" .. tostring(diagnostics.nativeBridgeReason or "missing") .. ")")
    elseif status == nil then
        addReason("native bridge status error")
    else
        if status.textOnly == true then
            addReason("bridge text-only fallback")
        end
        if preset == "hybrid" then
            if not P.HasPolicyFlag(P.POLICY_STT_DISABLED) and not bridgeComponentAvailable(status, "stt") then
                if status.captureAvailable == false then
                    addReason("no microphone capture device detected")
                else
                    addReason("local STT model unavailable")
                end
            end
            if not P.HasPolicyFlag(P.POLICY_TTS_DISABLED) and not bridgeComponentAvailable(status, "tts") then
                if status.playbackAvailable == false then
                    addReason("no playback audio device detected")
                else
                    addReason("local TTS model unavailable")
                end
            end
        end
    end

    return {
        reasons = reasons,
        isFallback = table.getn(reasons) > 0,
        policy = policy,
        diagnostics = diagnostics,
        bridgeStatus = status,
    }
end

local function cloudProviderText(label, policy, db)
    if P.HasPolicyFlag(P.POLICY_CLOUD_DISABLED) then
        return label .. ": Disabled by server policy"
    end
    if policy.cloudOptInRequired and not db.cloudConsent then
        return label .. ": Server cloud (opt-in required)"
    end
    return label .. ": Server cloud (opted in)"
end

local function componentStatusText(label, comp, status)
    if status == nil then
        return label .. ": Unavailable (native bridge not detected)"
    end
    local c = status[comp]
    if type(c) == "table" then
        local available = (c.available ~= false) and (c.loaded ~= false)
        local model = c.model
        if model == nil or model == "" then
            model = comp
        end
        if available then
            return label .. ": " .. tostring(model) .. " ready"
        end
        return label .. ": " .. tostring(model) .. " unavailable"
    elseif c == false then
        return label .. ": Unavailable"
    elseif c == true then
        return label .. ": Ready"
    elseif status.ready == true then
        return label .. ": Ready (bridge)"
    end
    return label .. ": Unknown"
end

function UI:UpdateModelLabels(policy, status)
    local preset = policy.effectivePreset or "hybrid"
    if P.HasPolicyFlag(P.POLICY_STT_DISABLED) then
        self.sttLabel:SetText("STT: Disabled by server policy")
    elseif preset == "cloud" then
        self.sttLabel:SetText(cloudProviderText("STT", policy, self.db))
    elseif preset == "custom" then
        if status ~= nil and (status.stt ~= nil or status.ready == true) then
            self.sttLabel:SetText(componentStatusText("STT (custom)", "stt", status))
        else
            self.sttLabel:SetText("STT: Custom preset (provider status unavailable)")
        end
    else
        self.sttLabel:SetText(componentStatusText("STT (local Whisper)", "stt", status))
    end

    if P.HasPolicyFlag(P.POLICY_TTS_DISABLED) then
        self.ttsLabel:SetText("TTS: Disabled by server policy")
    elseif preset == "cloud" then
        self.ttsLabel:SetText(cloudProviderText("TTS", policy, self.db))
    elseif preset == "custom" then
        if status ~= nil and (status.tts ~= nil or status.ready == true) then
            self.ttsLabel:SetText(componentStatusText("TTS (custom)", "tts", status))
        else
            self.ttsLabel:SetText("TTS: Custom preset (provider status unavailable)")
        end
    else
        self.ttsLabel:SetText(componentStatusText("TTS (local Pocket)", "tts", status))
    end

    local proxDisabled = P.HasPolicyFlag(P.POLICY_PROXIMITY_DISABLED)
    if policy.capsReceived and not P.HasPolicyFlag(P.POLICY_PROXIMITY_ENABLED) then
        proxDisabled = true
    end
    if proxDisabled then
        self.proxLabel:SetText("Proximity: Disabled by server policy")
    else
        self.proxLabel:SetText(componentStatusText("Proximity (Opus 48k)", "proximity", status))
    end
end

function UI:BuildDiagnosticsLines(eff)
    if eff == nil then
        eff = self:GetFallbackState()
    end
    local policy = eff.policy
    local diag = eff.diagnostics
    local status = eff.bridgeStatus
    local stats = P.GetStatsSnapshot()
    local lines = {}
    local function add(text)
        table.insert(lines, text)
    end

    add("Twow Voice " .. self.VERSION .. " (Lua 5.0 addon)")
    if policy.capsReceived then
        add("Server: CAPS ok proto=" .. tostring(policy.serverProto) .. " preset=" .. tostring(policy.effectivePreset) .. " catalog=" .. tostring(policy.voiceCatalogVersion))
    elseif policy.protocolMismatch then
        add("Server: PROTOCOL MISMATCH (fail-closed)")
    else
        add("Server: awaiting CAPS (use /twv hello)")
    end
    local flagNames = {}
    if P.HasPolicyFlag(P.POLICY_LOCKED) then
        table.insert(flagNames, "LOCKED")
    end
    if P.HasPolicyFlag(P.POLICY_CLOUD_FALLBACK) then
        table.insert(flagNames, "CLOUD_FALLBACK")
    end
    if P.HasPolicyFlag(P.POLICY_PROXIMITY_ENABLED) then
        table.insert(flagNames, "PROXIMITY_ON")
    end
    if P.HasPolicyFlag(P.POLICY_WORLD_CHAT_AUDIO) then
        table.insert(flagNames, "WORLD_CHAT_AUDIO")
    end
    if P.HasPolicyFlag(P.POLICY_STT_AUTO_ALL_CHANNELS) then
        table.insert(flagNames, "STT_AUTO_ALL_CHANNELS")
    end
    if P.HasPolicyFlag(P.POLICY_ALLOW_BOT_VOICE) then
        table.insert(flagNames, "ALLOW_BOT_VOICE")
    end
    if P.HasPolicyFlag(P.POLICY_HUMAN_VOICE_PROXIMITY) then
        table.insert(flagNames, "HUMAN_VOICE_PROXIMITY")
    end
    if P.HasPolicyFlag(P.POLICY_CLOUD_AUDIO_OPT_IN) then
        table.insert(flagNames, "CLOUD_OPT_IN")
    end
    if P.HasPolicyFlag(P.POLICY_VOICE_CMD_ENABLED) then
        table.insert(flagNames, "VOICE_CMD_ON")
    end
    if P.HasPolicyFlag(P.POLICY_TEXT_ONLY) then
        table.insert(flagNames, "TEXT_ONLY")
    end
    if P.HasPolicyFlag(P.POLICY_CLOUD_DISABLED) then
        table.insert(flagNames, "CLOUD_OFF")
    end
    if P.HasPolicyFlag(P.POLICY_STT_DISABLED) then
        table.insert(flagNames, "STT_OFF")
    end
    if P.HasPolicyFlag(P.POLICY_TTS_DISABLED) then
        table.insert(flagNames, "TTS_OFF")
    end
    if P.HasPolicyFlag(P.POLICY_PROXIMITY_DISABLED) then
        table.insert(flagNames, "PROX_OFF")
    end
    if P.HasPolicyFlag(P.POLICY_MAINTENANCE) then
        table.insert(flagNames, "MAINTENANCE")
    end
    if table.getn(flagNames) > 0 then
        add("Policy flags: " .. tostring(policy.policyFlags or 0) .. " [" .. table.concat(flagNames, ",") .. "]")
    else
        add("Policy flags: " .. tostring(policy.policyFlags or 0))
    end
    add("HELLO sent: " .. tostring(self.helloCount or 0) .. " | opt-in required: " .. (policy.cloudOptInRequired and "yes" or "no") .. " | consent: " .. (self.db.cloudConsent and "on" or "off"))
    add("World chat audio: " .. (P.IsWorldChatAudioEnabled() and "enabled by server policy" or "off (default; server policy bit 0x08 required)"))
    add("Auto STT all channels: " .. (P.IsSttAutoAllChannelsEnabled() and "enabled by server policy" or "off (default; SAY/PARTY only, server policy bit 0x2000 required)"))
    local srvPartyDiag = self.serverPartyVoice
    add("Party voice: local=" .. (self.db.partyVoiceEnabled and "on" or "off") .. " server=" .. (srvPartyDiag ~= nil and ((srvPartyDiag.enabled and "on" or "off") .. " (default " .. (srvPartyDiag.defaultEnabled and "on" or "off") .. ")") or "awaiting_ack"))
    local srvSelfDiag = self.serverSelfVoice
    add("Self voice: local=" .. (self.db.selfVoiceEnabled and "on" or "off") .. " server=" .. (srvSelfDiag ~= nil and ((srvSelfDiag.enabled and "on" or "off") .. " (default " .. (srvSelfDiag.defaultEnabled and "on" or "off") .. ")") or "awaiting_ack"))
    local srvHumanDiag = self.serverProxHuman
    local humanServerStr = "unsupported"
    if P.IsHumanVoiceProximitySupported() then
        if srvHumanDiag ~= nil then
            humanServerStr = (srvHumanDiag.effective and "on" or "off") .. " (default " .. (srvHumanDiag.defaultEnabled and "on" or "off") .. ", forced=" .. (srvHumanDiag.forcedGlobal and "yes" or "no") .. ")"
        else
            humanServerStr = "awaiting_ack"
        end
    end
    add("Human voices (prox/PTT): local=" .. (self.db.proxHumanVoices and "on" or "off") .. " server=" .. humanServerStr)
    add("Voice mode: requested=" .. tostring(self.db.voiceMode or "both") .. " effective=" .. tostring(self.effectiveVoiceMode or "players") .. " rev=" .. tostring(self.voiceModeRevision or 0) .. " reason=" .. tostring(self.voiceModeReason or "unknown"))
    add("Selected mode guide: " .. voiceModeHelp(self.db.voiceMode))
    add("Bot voice: ALLOW_BOT_VOICE=" .. (P.IsBotVoiceAllowedByServer() and "true" or "false") .. " hideBotChat=" .. ((self.db.hideBotChat and true or false) and "on" or "off") .. " (proximity voice only) effectiveHideBotChat=" .. ((self.effectiveHideBotChat and true or false) and "on" or "off") .. " showMySpokenText=" .. ((self.db.showMySpokenText and true or false) and "on" or "off"))
    add("Counters: rx=" .. tostring(stats.received) .. " lines=" .. tostring(stats.lines) .. " cancel=" .. tostring(stats.cancelled) .. " ack=" .. tostring(stats.acks) .. " dup=" .. tostring(stats.duplicate))
    add("Drops: fmt=" .. tostring(stats.badFormat) .. " ver=" .. tostring(stats.badVersion) .. " size=" .. tostring(stats.oversized) .. " mp=" .. tostring(stats.multipartRejected) .. " spoof=" .. tostring(stats.spoofedSender))
    add("Multipart: pending=" .. tostring(P.GetPendingMultipartCount()) .. " done=" .. tostring(stats.multipartCompleted) .. " exp=" .. tostring(stats.multipartExpired) .. " dup=" .. tostring(stats.multipartDuplicate))
    if status ~= nil then
        add("Bridge: build=7272 state=" .. tostring(status.bridgeState or 0) .. " ptt=" .. (status.ptt and "yes" or "no") .. " muted=" .. (status.muted and "yes" or "no") .. " textOnly=" .. (status.textOnly and "yes" or "no"))
        add("Relay: ticket=" .. (status.relayReady and "ACTIVE" or "NONE (click Proximity Opt-In)") .. " txPkts=" .. tostring(status.txPackets or 0) .. " rxPkts=" .. tostring(status.rxPackets or 0) .. " debug=" .. ((self.db ~= nil and self.db.debug) and "ON" or "OFF"))
    else
        add("Bridge: unavailable (" .. tostring(diag.nativeBridgeReason or "missing") .. ")")
    end
    add("VoiceOver: loaded=" .. (diag.voiceOverLoaded and "yes" or "no") .. " playing=" .. (diag.voiceOverPlaying and "yes" or "no") .. " api=" .. (diag.voiceOverQueueApi and "yes" or "no") .. " hold=" .. (diag.narrationHoldActive and "yes" or "no") .. " uncertain=" .. (diag.voiceOverStateUncertain and "yes" or "no"))
    add("AzerothVoices: " .. (diag.azerothVoicesLoaded and "detected (separate prefix/UI)" or "not detected"))
    add("Game SFX: " .. (diag.gameSoundMuted and "muted" or "audible") .. " (read-only " .. tostring(diag.gameCvarName) .. ")")
    local _, gateReason, gateDetail = C.GetAudioGate(self.db.muted, status)
    local gateText = "Audio gate: " .. tostring(gateReason)
    if gateDetail ~= nil and gateDetail ~= "" then
        gateText = gateText .. " (" .. tostring(gateDetail) .. ")"
    end
    add(gateText)
    local lastLine = P.state.lastLine
    if lastLine ~= nil then
        add("Last line: " .. lastLine.msgId .. " " .. lastLine.scope .. " " .. lastLine.voiceKey .. " bytes=" .. string.len(lastLine.text))
    else
        add("Last line: none")
    end
    local prompt = P.GetPendingPrompt()
    local lastAck = P.state.lastAck
    if prompt ~= nil then
        add("Prompt pending: " .. prompt.promptId .. " intent=" .. prompt.intent)
    elseif lastAck ~= nil then
        add("Last ack: " .. lastAck.ackId .. " " .. lastAck.status .. " " .. lastAck.intent)
    else
        add("Last ack: none")
    end
    add("Speech action: " .. sttActionLabel(self.db.sttAction) .. " | Last heard: " .. safeChatText(self.lastHeardText))
    local talkerCount = 0
    for _ in pairs(self.talkerMap) do
        talkerCount = talkerCount + 1
    end
    local speaking2dCount = 0
    for _ in pairs(self.speaking2dMap) do
        speaking2dCount = speaking2dCount + 1
    end
    local activeGuidCount = 0
    for _ in pairs(self.activeByGuid) do
        activeGuidCount = activeGuidCount + 1
    end
    local plateIconCount = 0
    for _, icon in pairs(self.nameplateIcons) do
        if icon ~= nil and icon:IsShown() then
            plateIconCount = plateIconCount + 1
        end
    end
    add(
        "Indicators: unit=" .. (self.db.showSpeakingIndicators and "on" or "off") ..
        " self=" .. (self.db.showSelfSpeakingIndicator and "on" or "off") ..
        " overhead=" .. (self.db.showOverheadSpeakingIndicators and "on" or "off") ..
        " | talkers=" .. tostring(talkerCount) ..
        " 2d=" .. tostring(speaking2dCount) ..
        " active=" .. tostring(activeGuidCount) ..
        " plates=" .. tostring(plateIconCount)
    )
    if eff.isFallback then
        add("Text fallback: YES - " .. table.concat(eff.reasons, "; "))
    else
        add("Text fallback: no")
    end
    add("Subtitle box: left-click drag to move | bottom-left grip to resize | right-click skip | Shift+right-click mute")
    add("Subtitle cmds: /twv testsubtitle | /twv subtitlesreset | /twv subtitlefont <10-24> | /twv subtitleslock [on|off|toggle]")
    return lines
end

function UI:Refresh(cachedStatus)
    if self.panel == nil then
        return
    end
    if self.db == nil then
        self:InitDB()
    end
    local eff = self:GetFallbackState(cachedStatus)
    local policy = eff.policy
    local diag = eff.diagnostics
    local status = eff.bridgeStatus
    local preset = policy.effectivePreset or "hybrid"
    local modeName = capitalize(preset)

    if policy.capsReceived then
        self.effectiveLabel:SetText("Effective mode: " .. modeName)
    else
        self.effectiveLabel:SetText("Effective mode: " .. modeName .. " (default; awaiting server)")
    end

    if policy.capsReceived and policy.locked then
        setBadge(self.lockBadge, "LOCKED BY SERVER", 1, 0.35, 0.3)
    elseif policy.capsReceived then
        setBadge(self.lockBadge, "SERVER POLICY", 1, 0.82, 0.25)
    else
        setBadge(self.lockBadge, "POLICY PENDING", 0.65, 0.65, 0.65)
    end
    self.preferredButton:SetText("Mode: " .. capitalize(self.db.preferredPreset))

    local requestedMode = self.db.voiceMode
    if not isValidVoiceMode(requestedMode) then
        requestedMode = "both"
        self.db.voiceMode = requestedMode
    end
    local effectiveMode = self.effectiveVoiceMode
    if not isValidVoiceMode(effectiveMode) then
        effectiveMode = "players"
        self.effectiveVoiceMode = effectiveMode
    end
    if self.voiceModeButton ~= nil then
        self.voiceModeButton:SetText("Mode: " .. voiceModeLabel(requestedMode))
    end
    if self.voiceModeHelpLabel ~= nil then
        self.voiceModeHelpLabel:SetText(voiceModeHelp(requestedMode))
    end
    if self.voiceModeStatusLabel ~= nil then
        self.voiceModeStatusLabel:SetText(
            "Requested: " .. voiceModeLabel(requestedMode) ..
            " | Effective: " .. voiceModeLabel(effectiveMode) ..
            " (" .. safeChatText(self.voiceModeReason or "awaiting_caps") .. ")"
        )
    end

    if eff.isFallback then
        setBadge(self.fallbackBadge, "TEXT FALLBACK", 1, 0.3, 0.25)
        self.fallbackText:SetText("Text fallback: " .. table.concat(eff.reasons, "; "))
        self.fallbackText:SetTextColor(1, 0.78, 0.55)
    else
        setBadge(self.fallbackBadge, "VOICE READY", 0.35, 0.95, 0.45)
        self.fallbackText:SetText("Voice route active (" .. modeName .. ").")
        self.fallbackText:SetTextColor(0.75, 0.95, 0.8)
    end

    local pttLive = (status ~= nil and status.ptt) or C.IsPttActive()
    if pttLive then
        setBadge(self.pttBadge, "PTT: LIVE", 1, 0.52, 0.25)
        self.pttHoldButton:SetText("TRANSMITTING...")
        self.pttToggleButton:SetText("Stop PTT")
    else
        setBadge(self.pttBadge, "PTT: IDLE", 0.65, 0.75, 0.82)
        self.pttHoldButton:SetText("Hold to Talk (PTT)")
        self.pttToggleButton:SetText("Toggle PTT")
    end

    self:UpdateModelLabels(policy, status)

    if status ~= nil then
        local micState = "Idle"
        if status.captureAvailable == false then
            micState = "No capture device"
        elseif pttLive then
            micState = "Transmitting (PTT held)"
        elseif status.muted then
            micState = "Muted (bridge)"
        end
        if self.db.muted then
            micState = "Muted by user"
        end
        if diag.gameSoundMuted then
            micState = "Game sound muted (read-only)"
        end
        self.micLabel:SetText("Mic: " .. micState)
        if pttLive then
            self.pttLabel:SetText("PTT: HELD (capturing)")
            self.pttLabel:SetTextColor(1, 0.5, 0.35)
        else
            self.pttLabel:SetText("PTT: Released / idle")
            self.pttLabel:SetTextColor(0.85, 0.9, 0.85)
        end
    else
        self.micLabel:SetText("Mic: Unavailable (native bridge: " .. tostring(diag.nativeBridgeReason or "missing") .. ")")
        self.pttLabel:SetText("PTT: Unavailable (no native bridge)")
        self.pttLabel:SetTextColor(0.7, 0.7, 0.7)
    end

    self.sttActionLabel:SetText("Action: " .. sttActionLabel(self.db.sttAction))
    self.lastHeardLabel:SetText("Last heard: " .. safeChatText(self.lastHeardText))

    self.suppressEvents = true
    self.consentCheck:SetChecked(self.db.cloudConsent and true or false)
    self.muteCheck:SetChecked(self.db.muted and true or false)
    if self.muteWhenMinimizedCheck ~= nil then
        self.muteWhenMinimizedCheck:SetChecked(self.db.muteWhenMinimized and true or false)
    end
    if self.fullDuplexCheck ~= nil then
        self.fullDuplexCheck:SetChecked(self.db.fullDuplex and true or false)
    end
    if self.hideBotChatCheck ~= nil then
        self.hideBotChatCheck:SetChecked(self.db.hideBotChat and true or false)
    end
    if self.showMySpokenTextCheck ~= nil then
        self.showMySpokenTextCheck:SetChecked(self.db.showMySpokenText and true or false)
    end
    if self.proxHumanVoicesCheck ~= nil then
        local proxHumanChecked = self.db.proxHumanVoices and true or false
        if self.serverProxHuman ~= nil then
            if self.serverProxHuman.forcedGlobal then
                proxHumanChecked = true
            elseif not self.db.proxHumanVoicesCustom then
                proxHumanChecked = self.serverProxHuman.effective and true or false
            end
        end
        self.proxHumanVoicesCheck:SetChecked(proxHumanChecked)
    end
    self.volumeSlider:SetValue(self.db.volume)
    if self.autoScopeCheck ~= nil then
        self.autoScopeCheck:SetChecked(self.db.autoScope and true or false)
    end
    if self.subtitlesEnabledCheck ~= nil then
        self.subtitlesEnabledCheck:SetChecked(self.db.subtitlesEnabled and true or false)
    end
    if self.selfSubtitlesEnabledCheck ~= nil then
        self.selfSubtitlesEnabledCheck:SetChecked(self.db.selfSubtitlesEnabled and true or false)
    end
    if self.chatSubtitlesEnabledCheck ~= nil then
        self.chatSubtitlesEnabledCheck:SetChecked(self.db.chatSubtitlesEnabled and true or false)
    end
    if self.multiSubtitlesEnabledCheck ~= nil then
        self.multiSubtitlesEnabledCheck:SetChecked(self.db.multiSubtitlesEnabled and true or false)
    end
    if self.subtitlesLockedCheck ~= nil then
        self.subtitlesLockedCheck:SetChecked(self.db.subtitlesLocked and true or false)
    end
    if self.subtitleFontLabel ~= nil then
        self.subtitleFontLabel:SetText("Font: " .. tostring(self.db.subtitleFontSize or 12))
    end
    self:ApplySubtitleLockState()
    if self.selfSubtitlesEnabledCheck ~= nil then
        if self.db.subtitlesEnabled then
            self.selfSubtitlesEnabledCheck:Enable()
            self.selfSubtitlesEnabledCheck:SetAlpha(1)
        else
            self.selfSubtitlesEnabledCheck:Disable()
            self.selfSubtitlesEnabledCheck:SetAlpha(0.55)
        end
    end
    if self.chatSubtitlesEnabledCheck ~= nil then
        if self.db.subtitlesEnabled then
            self.chatSubtitlesEnabledCheck:Enable()
            self.chatSubtitlesEnabledCheck:SetAlpha(1)
        else
            self.chatSubtitlesEnabledCheck:Disable()
            self.chatSubtitlesEnabledCheck:SetAlpha(0.55)
        end
    end
    if self.multiSubtitlesEnabledCheck ~= nil then
        if self.db.subtitlesEnabled then
            self.multiSubtitlesEnabledCheck:Enable()
            self.multiSubtitlesEnabledCheck:SetAlpha(1)
        else
            self.multiSubtitlesEnabledCheck:Disable()
            self.multiSubtitlesEnabledCheck:SetAlpha(0.55)
        end
    end
    local dispMin, dispMax, dispHear, dispPan, dispParty, capMax = self:GetEffectiveSpatialDisplay()
    if self.spatialMinSlider ~= nil then
        self.spatialMinSlider:SetValue(dispMin)
    end
    if self.spatialMaxSlider ~= nil then
        self.spatialMaxSlider:SetValue(dispMax)
    end
    if self.botsHearSlider ~= nil then
        self.botsHearSlider:SetValue(dispHear)
    end
    if self.stereoPanCheck ~= nil then
        self.stereoPanCheck:SetChecked(dispPan and true or false)
    end
    if self.includePartySpatialCheck ~= nil then
        self.includePartySpatialCheck:SetChecked(dispParty and true or false)
    end
    if self.showSpeakingIndicatorsCheck ~= nil then
        self.showSpeakingIndicatorsCheck:SetChecked(self.db.showSpeakingIndicators and true or false)
    end
    if self.showSelfSpeakingCheck ~= nil then
        self.showSelfSpeakingCheck:SetChecked(self.db.showSelfSpeakingIndicator and true or false)
    end
    if self.showOverheadSpeakingCheck ~= nil then
        self.showOverheadSpeakingCheck:SetChecked(self.db.showOverheadSpeakingIndicators and true or false)
    end
    if self.partyVoiceEnabledCheck ~= nil then
        local partyChecked = self.db.partyVoiceEnabled and true or false
        if self.serverPartyVoice ~= nil and self.serverPartyVoice.defaultEnabled == false then
            partyChecked = false
        end
        self.partyVoiceEnabledCheck:SetChecked(partyChecked)
    end
    if self.selfVoiceEnabledCheck ~= nil then
        local selfChecked = self.db.selfVoiceEnabled and true or false
        if self.serverSelfVoice ~= nil and self.serverSelfVoice.defaultEnabled == false then
            selfChecked = false
        end
        self.selfVoiceEnabledCheck:SetChecked(selfChecked)
    end
    self.suppressEvents = false

    if self.partyVoiceEnabledCheck ~= nil then
        if self.serverPartyVoice ~= nil and self.serverPartyVoice.defaultEnabled == false then
            self.partyVoiceEnabledCheck:Disable()
            self.partyVoiceEnabledCheck:SetAlpha(0.55)
            if self.partyVoiceEnabledCheck.label ~= nil then
                self.partyVoiceEnabledCheck.label:SetTextColor(0.62, 0.64, 0.68)
            end
        else
            self.partyVoiceEnabledCheck:Enable()
            self.partyVoiceEnabledCheck:SetAlpha(1)
            if self.partyVoiceEnabledCheck.label ~= nil then
                self.partyVoiceEnabledCheck.label:SetTextColor(0.92, 0.88, 0.76)
            end
        end
    end
    if self.selfVoiceEnabledCheck ~= nil then
        if self.serverSelfVoice ~= nil and self.serverSelfVoice.defaultEnabled == false then
            self.selfVoiceEnabledCheck:Disable()
            self.selfVoiceEnabledCheck:SetAlpha(0.55)
            if self.selfVoiceEnabledCheck.label ~= nil then
                self.selfVoiceEnabledCheck.label:SetTextColor(0.62, 0.64, 0.68)
            end
        else
            self.selfVoiceEnabledCheck:Enable()
            self.selfVoiceEnabledCheck:SetAlpha(1)
            if self.selfVoiceEnabledCheck.label ~= nil then
                self.selfVoiceEnabledCheck.label:SetTextColor(0.92, 0.88, 0.76)
            end
        end
    end

    if self.hideBotChatCheck ~= nil then
        if requestedMode == "both" or requestedMode == "bots" then
            self.hideBotChatCheck:Enable()
            self.hideBotChatCheck:SetAlpha(1)
            if self.hideBotChatCheck.label ~= nil then
                self.hideBotChatCheck.label:SetTextColor(0.92, 0.88, 0.76)
            end
        else
            self.hideBotChatCheck:Disable()
            self.hideBotChatCheck:SetAlpha(0.55)
            if self.hideBotChatCheck.label ~= nil then
                self.hideBotChatCheck.label:SetTextColor(0.62, 0.64, 0.68)
            end
        end
    end
    if self.showMySpokenTextCheck ~= nil then
        self.showMySpokenTextCheck:Enable()
        self.showMySpokenTextCheck:SetAlpha(1)
        if self.showMySpokenTextCheck.label ~= nil then
            self.showMySpokenTextCheck.label:SetTextColor(0.92, 0.88, 0.76)
        end
    end
    if self.proxHumanVoicesCheck ~= nil then
        local proxHumanSupported = P.IsHumanVoiceProximitySupported()
        local proxHumanForced = (self.serverProxHuman ~= nil and self.serverProxHuman.forcedGlobal == true)
        local proxHumanCanEdit = (not proxHumanForced) and proxHumanSupported and (requestedMode == "both" or requestedMode == "bots")
        if proxHumanCanEdit then
            self.proxHumanVoicesCheck:Enable()
            self.proxHumanVoicesCheck:SetAlpha(1)
            if self.proxHumanVoicesCheck.label ~= nil then
                self.proxHumanVoicesCheck.label:SetTextColor(0.92, 0.88, 0.76)
            end
        else
            self.proxHumanVoicesCheck:Disable()
            self.proxHumanVoicesCheck:SetAlpha(0.55)
            if self.proxHumanVoicesCheck.label ~= nil then
                self.proxHumanVoicesCheck.label:SetTextColor(0.62, 0.64, 0.68)
            end
        end
    end

    local requiredText = "unknown"
    if policy.capsReceived then
        if policy.cloudOptInRequired then
            requiredText = "YES"
        else
            requiredText = "NO"
        end
    end
    local userConsentText = "OPTED OUT (default)"
    if self.db.cloudConsent then
        userConsentText = "OPTED IN"
    end
    self.consentStatus:SetText("Server requires opt-in: " .. requiredText .. " | You: " .. userConsentText)
    if self.db.cloudConsent then
        self.consentStatus:SetTextColor(0.55, 0.95, 0.6)
    else
        self.consentStatus:SetTextColor(1, 0.8, 0.5)
    end

    local prompt = P.GetPendingPrompt()
    if prompt ~= nil then
        self.promptStatusLabel:SetText("Pending prompt: " .. safeChatText(prompt.intent) .. " (" .. safeChatText(prompt.promptId) .. ")")
    else
        self.promptStatusLabel:SetText("Pending prompt: none")
    end

    if self.db.autoScope then
        local autoCh = self:ResolveAutoChatTarget()
        self.scopeLabel:SetText("Channel: Auto (" .. string.lower(tostring(autoCh or "say")) .. ")")
        if self.scopeButton ~= nil then
            self.scopeButton:Disable()
            self.scopeButton:SetAlpha(0.5)
        end
    else
        self.scopeLabel:SetText("Channel: " .. tostring(self.db.scope) .. " (manual)")
        if self.scopeButton ~= nil then
            self.scopeButton:Enable()
            self.scopeButton:SetAlpha(1)
        end
    end
    local targetName = "None"
    if type(UnitName) == "function" then
        local ok, name = pcall(UnitName, "target")
        if ok and name ~= nil and name ~= "" then
            targetName = tostring(name)
        end
    end
    self.targetLabel:SetText("Target: " .. targetName)

    self.volumeLabel:SetText("Volume: " .. tostring(self.db.volume) .. "%")
    if self.spatialMinLabel ~= nil then
        self.spatialMinLabel:SetText("Full-volume distance: " .. tostring(dispMin) .. " yd")
    end
    if self.spatialMaxLabel ~= nil then
        self.spatialMaxLabel:SetText("Max hear distance: " .. tostring(dispMax) .. " yd (cap " .. tostring(capMax) .. ")")
    end
    if self.botsHearLabel ~= nil then
        self.botsHearLabel:SetText("Bot hearing radius: " .. tostring(dispHear) .. " yd")
    end
    local sttLangMode = self.db.sttLangMode
    if not isValidSttLangMode(sttLangMode) then
        sttLangMode = "primary"
        self.db.sttLangMode = sttLangMode
    end
    local srvLang = self.serverSttLang
    local primaryLang = (srvLang ~= nil and type(srvLang.primary) == "string" and srvLang.primary ~= "" and srvLang.primary) or "en"
    local secondaryLang = (srvLang ~= nil and type(srvLang.secondary) == "string" and srvLang.secondary) or ""
    local primaryBtnText = string.upper(primaryLang)
    local pairBtnText = "EN+EL"
    if srvLang ~= nil then
        if secondaryLang ~= "" and secondaryLang ~= primaryLang then
            pairBtnText = string.upper(primaryLang .. "+" .. secondaryLang)
        else
            pairBtnText = "Dual"
        end
    end
    local allowAuto = (srvLang == nil or srvLang.allowAuto ~= false)
    local pairEnabled = allowAuto and (srvLang == nil or (secondaryLang ~= "" and secondaryLang ~= primaryLang))
    setSegmentButtonState(self.sttLangPrimaryBtn, primaryBtnText, sttLangMode == "primary", true)
    setSegmentButtonState(self.sttLangPairBtn, pairBtnText, sttLangMode == "pair", pairEnabled)
    setSegmentButtonState(self.sttLangAutoBtn, "Auto", sttLangMode == "auto", allowAuto)
    if self.sttLangStatusLabel ~= nil then
        local statusText = "Mode: Primary (fastest)"
        if srvLang ~= nil and srvLang.allowAuto == false then
            statusText = "Mode: Primary (" .. primaryBtnText .. ", server locked)"
        elseif srvLang ~= nil and srvLang.effective ~= sttLangMode then
            statusText = "Mode: " .. sttLangModeLabel(srvLang.effective) .. " (requested " .. sttLangModeLabel(sttLangMode) .. ")"
        elseif sttLangMode == "primary" then
            if srvLang ~= nil then
                statusText = "Mode: Primary (" .. primaryBtnText .. ", fastest)"
            else
                statusText = "Mode: Primary (fastest)"
            end
        elseif sttLangMode == "pair" then
            statusText = "Mode: Dual (" .. pairBtnText .. ")"
        else
            statusText = "Mode: Auto (any language)"
        end
        self.sttLangStatusLabel:SetText(statusText)
    end
    if self.proxStatusLabel ~= nil then
        local srv = self.serverVoicePrefs
        local lines = {}
        table.insert(lines, "Source: " .. (self.db.spatialCustom and "Custom override (per-player)" or "Server .conf default"))
        table.insert(lines, "Applied: full " .. tostring(dispMin) .. " yd | max " .. tostring(dispMax) .. " yd | hear " .. tostring(dispHear) .. " yd")
        table.insert(lines, "Pan: " .. (dispPan and "ON" or "OFF") .. " | Party spatial: " .. (dispParty and "ON" or "OFF"))
        if srv ~= nil then
            table.insert(lines, " ")
            table.insert(lines, "Server .conf defaults:")
            table.insert(lines, "  full " .. tostring(srv.defaultMinRange) .. " yd | max " .. tostring(srv.defaultMaxRange) .. " yd | hear " .. tostring(srv.defaultBotsHearRadius) .. " yd")
            table.insert(lines, "  pan " .. (srv.defaultStereoPan and "ON" or "OFF") .. " | party " .. (srv.defaultIncludeParty and "ON" or "OFF"))
            table.insert(lines, "Server hard cap: " .. tostring(srv.capMaxRange) .. " yd")
        else
            table.insert(lines, " ")
            table.insert(lines, "Server defaults: awaiting V1|VOICE_PREFS_ACK")
        end
        self.proxStatusLabel:SetText(table.concat(lines, "\n"))
    end
    local profName = tostring(self.db.voiceProfile or "auto")
    if profName == "auto" then
        self.profileLabel:SetText("Voice: auto (by race)")
    else
        self.profileLabel:SetText("Voice: " .. profName)
    end
    self.diagText:SetText(table.concat(self:BuildDiagnosticsLines(eff), "\n"))
    if self.debugToggleBtn ~= nil then
        self.debugToggleBtn:SetText((self.db.debug and "Debug Log: ON") or "Debug Log: OFF")
    end
    self:UpdateMinimapButtonState()
end

function UI:Show()
    local panel = self:BuildPanel()
    panel:Show()
    panel:Raise()
    self:Refresh()
end

function UI:Hide()
    if self.panel ~= nil then
        self:SaveWindowPosition()
        self.panel:Hide()
    end
end

function UI:Toggle()
    if self.panel ~= nil and self.panel:IsShown() then
        self:Hide()
    else
        self:Show()
    end
end

function UI:SetPtt(active)
    local nextState = active and true or false
    local bridge = C.GetNativeBridge()
    if bridge == nil then
        if nextState then
            self:Chat("Push-to-Talk requires twow-voice-bridge.dll (native bridge not detected).")
        end
        return false
    end
    if type(bridge.SetPtt) ~= "function" then
        if nextState then
            self:Chat("Push-to-Talk needs updated twow-voice-bridge.dll (TwowVoiceNative_SetPtt missing).")
        end
        return false
    end
    if nextState then
        self:CapturePttChatTarget()
        local st = getBridgeStatusSafe()
        if st ~= nil and st.relayReady == false and not self.warnedMissingRelayTicket then
            self.warnedMissingRelayTicket = true
            self:Chat("Note: No relay ticket yet — click Proximity Opt-In (.voice optin on) to transmit voice.")
        end
    end
    C.SetPttActive(nextState)
    if nextState then
        -- Sync captured active chat channel after PTT becomes active so FlushVoiceModeSync uses it.
        self:ScheduleVoiceModeSync(0, true)
    end
    self:UpdateMinimapButtonState()
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
    return true
end

function UI:TogglePtt()
    self:SetPtt(not C.IsPttActive())
end

function UI:OnKeyBindPtt(keystate)
    if keystate == "down" then
        self:SetPtt(true)
    elseif keystate == "up" then
        self:SetPtt(false)
    end
end

function UI:SetSttAction(action)
    local nextAct = string.lower(tostring(action or ""))
    if not isValidSttAction(nextAct) then
        self:Chat("Invalid STT action. Valid: auto")
        return false
    end
    self.db.sttAction = nextAct
    self:Chat("Speech action set to: " .. sttActionLabel(nextAct) .. ".")
    self:Refresh()
    return true
end

function UI:CycleSttAction()
    local current = self.db.sttAction
    local nextIndex = 1
    for i = 1, table.getn(self.STT_ACTIONS) do
        if self.STT_ACTIONS[i] == current then
            if i >= table.getn(self.STT_ACTIONS) then
                nextIndex = 1
            else
                nextIndex = i + 1
            end
            break
        end
    end
    self:SetSttAction(self.STT_ACTIONS[nextIndex])
end

function UI:SendProximityOptIn(enable)
    if type(SendChatMessage) ~= "function" then
        self:Chat("SendChatMessage API unavailable.")
        return false
    end
    local cmd = enable and ".voice optin on" or ".voice optin off"
    pcall(SendChatMessage, cmd, "SAY")
    self:Chat("Sent " .. cmd .. " to server.")
    return true
end

local function getChatEditBoxAttribute(editBox, attr)
    if editBox == nil or type(editBox.GetAttribute) ~= "function" then
        return nil
    end
    local ok, value = pcall(editBox.GetAttribute, editBox, attr)
    if not ok then
        return nil
    end
    return value
end

local function getChatEditBoxField(editBox, field)
    if editBox == nil then
        return nil
    end
    local value = editBox[field]
    if value == nil then
        value = getChatEditBoxAttribute(editBox, field)
    end
    return value
end

local function isInParty()
    if type(GetNumPartyMembers) ~= "function" then
        return false
    end
    local ok, count = pcall(GetNumPartyMembers)
    if not ok then
        return false
    end
    return (tonumber(count) or 0) > 0
end

local function isInRaid()
    if type(GetNumRaidMembers) ~= "function" then
        return false
    end
    local ok, count = pcall(GetNumRaidMembers)
    if not ok then
        return false
    end
    return (tonumber(count) or 0) > 0
end

local function isInPartyOrRaid()
    return isInParty() or isInRaid()
end

local function isInGuild()
    if type(IsInGuild) ~= "function" then
        return false
    end
    local ok, result = pcall(IsInGuild)
    if not ok then
        return false
    end
    return result and true or false
end

function UI:ResolveAutoChatTarget()
    if self.db ~= nil and self.db.autoScope == false then
        local manual = string.lower(tostring(self.db.scope or "say"))
        if manual == "party" then
            if isInPartyOrRaid() then
                return "PARTY", nil, nil
            end
            return "SAY", nil, nil
        elseif manual == "yell" then
            return "YELL", nil, nil
        elseif manual == "raid" then
            if isInRaid() then
                return "RAID", nil, nil
            elseif isInPartyOrRaid() then
                return "PARTY", nil, nil
            end
            return "SAY", nil, nil
        elseif manual == "guild" then
            if isInGuild() then
                return "GUILD", nil, nil
            end
            return "SAY", nil, nil
        elseif manual == "officer" then
            if isInGuild() then
                return "OFFICER", nil, nil
            end
            return "SAY", nil, nil
        elseif manual == "whisper" then
            if type(UnitName) == "function" then
                local okT, tName = pcall(UnitName, "target")
                if okT and type(tName) == "string" and tName ~= "" then
                    return "WHISPER", nil, tName
                end
            end
            return "SAY", nil, nil
        end
        return "SAY", nil, nil
    end

    local editBox = nil
    local editBoxActive = false
    if type(ChatEdit_GetActiveWindow) == "function" then
        local okEb, activeEb = pcall(ChatEdit_GetActiveWindow)
        if okEb and activeEb ~= nil then
            editBox = activeEb
            editBoxActive = true
        end
    end
    if editBox == nil and DEFAULT_CHAT_FRAME ~= nil and DEFAULT_CHAT_FRAME.editBox ~= nil then
        editBox = DEFAULT_CHAT_FRAME.editBox
    end
    if editBox == nil then
        editBox = ChatFrameEditBox
    end
    if editBox ~= nil and not editBoxActive and type(editBox.IsShown) == "function" then
        local okShown, isShown = pcall(editBox.IsShown, editBox)
        if okShown and isShown then
            editBoxActive = true
        end
    end
    local rawType = nil
    local rawLanguage = nil
    local rawChannelTarget = nil
    local rawTellTarget = nil
    if editBox ~= nil then
        local stickyType = editBox.stickyType
        if stickyType == nil or stickyType == "" then
            stickyType = getChatEditBoxAttribute(editBox, "stickyType")
        end
        local chatField = getChatEditBoxField(editBox, "chatType")
        -- In WoW 1.12, ChatFrameEditBox.chatType often resets to "SAY" once closed,
        -- while stickyType keeps the last sticky channel (such as "PARTY").
        if editBoxActive then
            rawType = chatField
            if rawType == nil or rawType == "" then
                rawType = stickyType
            end
        else
            rawType = stickyType
            if rawType == nil or rawType == "" then
                rawType = chatField
            end
        end
        rawLanguage = getChatEditBoxField(editBox, "language")
        rawChannelTarget = getChatEditBoxField(editBox, "channelTarget")
        rawTellTarget = getChatEditBoxField(editBox, "tellTarget")
    end
    local chatType = string.upper(tostring(rawType or ""))
    local language = nil
    if type(rawLanguage) == "string" and rawLanguage ~= "" then
        language = rawLanguage
    end

    local allChannels = P.IsSttAutoAllChannelsEnabled()
    if not allChannels then
        if chatType == "SAY" then
            return "SAY", language, nil
        end
        if chatType == "PARTY" and isInPartyOrRaid() then
            return "PARTY", language, nil
        end
        if chatType == "" then
            return "SAY", language, nil
        end
        if isInPartyOrRaid() then
            return "PARTY", language, nil
        end
        return "SAY", language, nil
    end

    if chatType == "SAY" then
        return "SAY", language, nil
    elseif chatType == "YELL" then
        return "YELL", language, nil
    elseif chatType == "EMOTE" then
        return "EMOTE", language, nil
    elseif chatType == "PARTY" then
        if isInPartyOrRaid() then
            return "PARTY", language, nil
        end
    elseif chatType == "RAID" then
        if isInRaid() then
            return "RAID", language, nil
        end
    elseif chatType == "RAID_WARNING" then
        if isInRaid() then
            return "RAID_WARNING", language, nil
        end
    elseif chatType == "BATTLEGROUND" then
        if isInRaid() then
            return "BATTLEGROUND", language, nil
        end
    elseif chatType == "GUILD" then
        if isInGuild() then
            return "GUILD", language, nil
        end
    elseif chatType == "OFFICER" then
        if isInGuild() then
            return "OFFICER", language, nil
        end
    elseif chatType == "WHISPER" then
        if type(rawTellTarget) == "string" then
            local tellName = trimText(rawTellTarget)
            if tellName ~= "" then
                return "WHISPER", language, tellName
            end
        end
    elseif chatType == "CHANNEL" then
        local chNum = tonumber(rawChannelTarget)
        if chNum ~= nil and chNum >= 1 then
            return "CHANNEL", language, chNum
        end
    end
    if isInPartyOrRaid() then
        return "PARTY", language, nil
    end
    return "SAY", language, nil
end

function UI:NormalizeScopeForProtocol(chatType)
    local upper = string.upper(tostring(chatType or ""))
    local scope = "say"
    if upper == "YELL" then
        scope = "yell"
    elseif upper == "PARTY" then
        scope = "party"
    elseif upper == "RAID" or upper == "RAID_WARNING" or upper == "BATTLEGROUND" then
        scope = "raid"
    elseif upper == "GUILD" then
        scope = "guild"
    elseif upper == "OFFICER" then
        scope = "officer"
    elseif upper == "WHISPER" then
        scope = "whisper"
    elseif upper == "EMOTE" or upper == "CHANNEL" or upper == "SAY" then
        scope = "say"
    end
    if P.SCOPE_NAMES[scope] then
        return scope
    end
    return "say"
end

function UI:CapturePttChatTarget()
    local chatType, language, target = self:ResolveAutoChatTarget()
    local captured = {
        chatType = chatType,
        language = language,
        target = target,
        scope = self:NormalizeScopeForProtocol(chatType),
    }
    self.pttCapturedTarget = captured
    return captured
end

function UI:DispatchSttResult(stt, cachedStatus)
    if type(stt) ~= "table" or not stt.valid then
        return
    end
    local captured = self.pttCapturedTarget
    if stt.tainted then
        self.pttCapturedTarget = nil
        self.lastHeardText = "(tainted by playback - ignored)"
        self:Chat("Push-to-Talk speech ignored because game/TTS audio was playing during capture.")
        if self.panel ~= nil and self.panel:IsShown() then
            self:Refresh(cachedStatus)
        end
        return
    end
    local text = trimText(stt.text)
    if text == "" then
        return
    end
    self.pttCapturedTarget = nil
    self.lastHeardText = text
    local myName = "You"
    if type(UnitName) == "function" then
        local okN, n = pcall(UnitName, "player")
        if okN and type(n) == "string" and n ~= "" then
            myName = n
        end
    end
    local echoChatType = "SAY"
    if type(captured) == "table" and type(captured.chatType) == "string" and captured.chatType ~= "" then
        echoChatType = string.upper(captured.chatType)
    else
        local resolvedType = self:ResolveAutoChatTarget()
        if type(resolvedType) == "string" and resolvedType ~= "" then
            echoChatType = string.upper(resolvedType)
        end
    end
    if self.db ~= nil and self.db.subtitlesEnabled and self.db.selfSubtitlesEnabled then
        local selfScope = self:NormalizeScopeForProtocol(echoChatType)
        self:ShowSubtitleForLine(myName .. " (You)", "", { text = text, scope = selfScope })
    end
    if stt.displayOnly then
        -- Option 2 (both): server routes the transcript directly; never call SendChatMessage
        -- (avoids double bot/NPC replies). Optionally echo locally in chat styled like real /say or /party.
        if self.db ~= nil and self.db.showMySpokenText then
            self:EchoFakeNormalChat(myName, text, echoChatType)
        end
        if self.panel ~= nil and self.panel:IsShown() then
            self:Refresh(cachedStatus)
        end
        return
    end
    if type(SendChatMessage) == "function" then
        local chatType, language, target
        if type(captured) == "table" then
            chatType = captured.chatType
            language = captured.language
            target = captured.target
        else
            chatType, language, target = self:ResolveAutoChatTarget()
        end
        if target ~= nil then
            pcall(SendChatMessage, text, chatType, language, target)
        elseif language ~= nil then
            pcall(SendChatMessage, text, chatType, language)
        else
            pcall(SendChatMessage, text, chatType)
        end
    else
        self:Chat("Heard: " .. safeChatText(text))
    end
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh(cachedStatus)
    end
end

function UI:SetMuted(muted)
    local nextMuted = muted and true or false
    if self.db.muted == nextMuted then
        return
    end
    self.db.muted = nextMuted
    C.CallBridge1("SetMuted", nextMuted)
    if nextMuted then
        self:Chat("Voice playback muted.")
    else
        self:Chat("Voice playback unmuted.")
    end
    self:Refresh()
end

function UI:SetFullDuplex(enable)
    if self.db == nil then
        self:InitDB()
    end
    local nextEnable = enable and true or false
    if self.db.fullDuplex == nextEnable then
        return
    end
    self.db.fullDuplex = nextEnable
    local ok = C.CallBridge1("SetFullDuplex", nextEnable)
    if not ok then
        self:Chat("Keep voices playing while talking saved, but native bridge update unavailable.")
    elseif nextEnable then
        self:Chat("Keep voices playing while talking: ON (best with headphones to avoid mic echo).")
    else
        self:Chat("Keep voices playing while talking: OFF (half-duplex; voices pause during PTT).")
    end
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
end

function UI:SetMuteWhenMinimized(enable)
    local nextEnable = enable and true or false
    if self.db == nil then
        self:InitDB()
    end
    if self.db.muteWhenMinimized == nextEnable then
        return
    end
    self.db.muteWhenMinimized = nextEnable
    local ok = C.CallBridge1("SetMuteWhenMinimized", nextEnable)
    self:Chat("Stop voice when game is minimized: " .. (nextEnable and "ON" or "OFF") .. (ok and "." or " (needs updated twow-voice-bridge.dll)."))
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
end

function UI:ToggleMute()
    self:SetMuted(not self.db.muted)
end

function UI:SetVolume(value)
    local num = tonumber(value)
    if num == nil then
        return false
    end
    num = math.floor(num + 0.5)
    if num < 0 then
        num = 0
    elseif num > 100 then
        num = 100
    end
    if self.db.volume == num then
        return true
    end
    self.db.volume = num
    C.CallBridge1("SetVolume", num)
    if self.volumeLabel ~= nil then
        self.volumeLabel:SetText("Volume: " .. tostring(num) .. "%")
    end
    return true
end

function UI:SetCloudConsent(enabled)
    local nextConsent = enabled and true or false
    if self.db.cloudConsent == nextConsent then
        return
    end
    self.db.cloudConsent = nextConsent
    C.CallBridge1("SetCloudConsent", nextConsent)
    if P.state.capsReceived then
        local ok, reason = P.SendConsent(nextConsent)
        if ok then
            if nextConsent then
                self:Chat("Cloud audio consent: ON. Server notified; cloud audio remains subject to server policy and spend cap.")
            else
                self:Chat("Cloud audio consent: OFF. Server notified.")
            end
        else
            self:Chat("Cloud audio consent saved locally (" .. (nextConsent and "ON" or "OFF") .. "), but server send failed: " .. tostring(reason) .. ".")
        end
    else
        if nextConsent then
            self:Chat("Cloud audio consent saved locally: ON. It will be sent after server policy is received.")
        else
            self:Chat("Cloud audio consent saved locally: OFF.")
        end
    end
    self:Refresh()
end

function UI:SetAutoScope(enabled)
    if self.db == nil then
        self:InitDB()
    end
    local nextVal = enabled and true or false
    self.db.autoScope = nextVal
    if nextVal then
        self:Chat("Channel mode: Auto-follow active chat box (/say, /party, etc.).")
    else
        self:Chat("Channel mode: Manual (" .. tostring(self.db.scope) .. "). Use Next to switch.")
    end
    self:ScheduleVoiceModeSync(0, true)
    self:Refresh()
end

function UI:SetSubtitlesEnabled(enabled)
    if self.db == nil then
        self:InitDB()
    end
    self.db.subtitlesEnabled = enabled and true or false
    if not self.db.subtitlesEnabled then
        self:HideSubtitle(true)
    elseif not self.db.subtitlesLocked then
        self:RenderSubtitles()
    end
    self:Chat("Subtitles " .. (self.db.subtitlesEnabled and "enabled." or "disabled."))
    self:Refresh()
end

function UI:SetSelfSubtitlesEnabled(enabled)
    if self.db == nil then
        self:InitDB()
    end
    self.db.selfSubtitlesEnabled = enabled and true or false
    self:Chat("Your own subtitles " .. (self.db.selfSubtitlesEnabled and "enabled." or "disabled."))
    self:Refresh()
end

function UI:SetChatSubtitlesEnabled(enabled)
    if self.db == nil then
        self:InitDB()
    end
    self.db.chatSubtitlesEnabled = enabled and true or false
    self:Chat("Normal chat subtitles " .. (self.db.chatSubtitlesEnabled and "enabled." or "disabled."))
    self:Refresh()
end

function UI:SetMultiSubtitlesEnabled(enabled)
    if self.db == nil then
        self:InitDB()
    end
    local nextVal = enabled and true or false
    self.db.multiSubtitlesEnabled = nextVal
    if not nextVal and self.subtitleEntries ~= nil then
        while table.getn(self.subtitleEntries) > 1 do
            table.remove(self.subtitleEntries, 1)
        end
        self:RenderSubtitles()
    end
    self:Chat("Multi-speaker stacked subtitles " .. (nextVal and "enabled (up to 4 lines)." or "disabled (single line)."))
    self:Refresh()
end

function UI:SetSubtitlesLocked(locked)
    if self.db == nil then
        self:InitDB()
    end
    self.db.subtitlesLocked = locked and true or false
    self:ApplySubtitleLockState()
    if self.db.subtitlesLocked then
        if self.subtitleEntries == nil or table.getn(self.subtitleEntries) == 0 then
            self:HideSubtitle(true)
        else
            self:RenderSubtitles()
        end
    elseif self.db.subtitlesEnabled then
        self:RenderSubtitles()
    end
    self:Chat("Subtitle window " .. (self.db.subtitlesLocked and "locked (drag & resize disabled, auto-hides when idle)." or "unlocked (stays visible so you can move & resize)."))
    self:Refresh()
end

function UI:SetSubtitleFontSize(size)
    if self.db == nil then
        self:InitDB()
    end
    local n = tonumber(size)
    if n == nil then
        self:Chat("Usage: /twv subtitlefont <10-24|+|-|reset> (current: " .. tostring(self.db.subtitleFontSize or 12) .. ")")
        return false
    end
    local clamped = math.floor(n + 0.5)
    if clamped < 10 then
        clamped = 10
    elseif clamped > 24 then
        clamped = 24
    end
    self.db.subtitleFontSize = clamped
    self:ApplySubtitleLayout()
    self:Chat("Subtitle font size set to " .. tostring(clamped) .. ".")
    self:Refresh()
    return true
end

function UI:SetSubtitleSize(width, height)
    if self.db == nil then
        self:InitDB()
    end
    local wNum = tonumber(width)
    if wNum == nil then
        self:Chat("Usage: /twv subtitlesize <260-1000> [0|48-360] | reset")
        return false
    end
    local w = math.floor(wNum + 0.5)
    if w < 260 then
        w = 260
    elseif w > 1000 then
        w = 1000
    end
    self.db.subtitleWidth = w
    if height ~= nil then
        local hNum = tonumber(height)
        if hNum == nil or hNum <= 0 then
            self.db.subtitleHeight = 0
        else
            local h = math.floor(hNum + 0.5)
            if h < 48 then
                h = 48
            elseif h > 360 then
                h = 360
            end
            self.db.subtitleHeight = h
        end
    end
    if self.subtitleFrame ~= nil then
        self.subtitleFrame:SetWidth(self.db.subtitleWidth)
    end
    self:ApplySubtitleLayout()
    local hText = (self.db.subtitleHeight and self.db.subtitleHeight > 0) and tostring(self.db.subtitleHeight) or "auto"
    self:Chat("Subtitle size set to " .. tostring(self.db.subtitleWidth) .. " x " .. hText .. ".")
    return true
end

function UI:SetScope(scope)
    local nextScope = string.lower(tostring(scope or ""))
    if not isValidUiScope(nextScope) then
        self:Chat("Invalid scope '" .. safeChatText(scope) .. "'. Valid: " .. table.concat(self.SCOPES, ", "))
        return false
    end
    self.db.scope = nextScope
    C.CallBridge1("SetScope", nextScope)
    self:ScheduleVoiceModeSync(0, true)
    self:Chat("Target scope set to " .. nextScope .. ".")
    self:Refresh()
    return true
end

function UI:CycleScope()
    local current = self.db.scope
    local nextIndex = 1
    for i = 1, table.getn(self.SCOPES) do
        if self.SCOPES[i] == current then
            if i >= table.getn(self.SCOPES) then
                nextIndex = 1
            else
                nextIndex = i + 1
            end
            break
        end
    end
    self:SetScope(self.SCOPES[nextIndex])
end

function UI:GetProfileOptions()
    local options = { "auto" }
    local seen = { auto = true }
    if type(self.BUILTIN_PIPER_PROFILES) == "table" then
        for i = 1, table.getn(self.BUILTIN_PIPER_PROFILES) do
            local key = self.BUILTIN_PIPER_PROFILES[i]
            if type(key) == "string" and isSafeProfileKey(key) and not seen[key] then
                table.insert(options, key)
                seen[key] = true
            end
        end
    end
    local status = getBridgeStatusSafe()
    if status ~= nil and type(status.profiles) == "table" then
        for i = 1, table.getn(status.profiles) do
            local key = status.profiles[i]
            if type(key) == "string" and isSafeProfileKey(key) and not seen[key] then
                table.insert(options, key)
                seen[key] = true
            end
        end
    end
    if not seen[self.db.voiceProfile] then
        table.insert(options, self.db.voiceProfile)
    end
    return options
end

function UI:CycleProfile()
    local options = self:GetProfileOptions()
    local current = self.db.voiceProfile
    local nextIndex = 1
    for i = 1, table.getn(options) do
        if options[i] == current then
            if i >= table.getn(options) then
                nextIndex = 1
            else
                nextIndex = i + 1
            end
            break
        end
    end
    self:SetProfile(options[nextIndex])
end

function UI:SetProfile(key)
    local nextKey = string.lower(tostring(key or ""))
    if not isSafeProfileKey(nextKey) then
        self:Chat("Invalid voice profile key. Use 'auto' or a Piper voice name like 'human_male' (max 32 chars).")
        return false
    end
    self.db.voiceProfile = nextKey
    C.CallBridge1("SetProfile", nextKey)
    if P ~= nil and P.SendVoiceProfile ~= nil then
        P.SendVoiceProfile(nextKey)
    end
    if nextKey == "auto" then
        self:Chat("Voice profile set to auto (by race & gender).")
    else
        self:Chat("Voice profile forced to " .. nextKey .. " (click Next to change, or select auto).")
    end
    self:Refresh()
    return true
end

function UI:SetPreferredPreset(preset)
    local nextPreset = string.lower(tostring(preset or ""))
    if not isValidPreset(nextPreset) then
        self:Chat("Invalid mode. Use hybrid, cloud, or custom.")
        return false
    end
    if P.IsPolicyLocked() then
        self:Chat("Mode is locked by server policy (effective: " .. capitalize(P.state.effectivePreset) .. ").")
        return false
    end
    self.db.preferredPreset = nextPreset
    self:Chat("Preferred mode set to " .. capitalize(nextPreset) .. ". Server policy remains authoritative.")
    self:Refresh()
    return true
end

function UI:CyclePreferredMode()
    local current = self.db.preferredPreset
    local nextIndex = 1
    for i = 1, table.getn(self.PRESET_LIST) do
        if self.PRESET_LIST[i] == current then
            if i >= table.getn(self.PRESET_LIST) then
                nextIndex = 1
            else
                nextIndex = i + 1
            end
            break
        end
    end
    self:SetPreferredPreset(self.PRESET_LIST[nextIndex])
end

function UI:OnPreferredModeClick()
    if P.IsPolicyLocked() then
        self:Chat("Mode is locked by server policy (effective: " .. capitalize(P.state.effectivePreset) .. ").")
        return
    end
    self:CyclePreferredMode()
end

function UI:ApplyEffectiveVoiceMode(mode, reason, forceBridgeSync)
    local nextMode = "players"
    if isValidVoiceMode(mode) then
        nextMode = mode
    end
    local prevMode = self.effectiveVoiceMode
    if not isValidVoiceMode(prevMode) then
        prevMode = "players"
    end
    local changed = (nextMode ~= prevMode)
    if changed and C.IsPttActive() then
        self:SetPtt(false)
    end
    self.effectiveVoiceMode = nextMode
    if reason ~= nil and tostring(reason) ~= "" then
        self.voiceModeReason = tostring(reason)
    elseif self.voiceModeReason == nil or self.voiceModeReason == "" then
        self.voiceModeReason = "ok"
    end
    if changed or forceBridgeSync == true or self.bridgeVoiceMode ~= nextMode then
        C.CallBridge1("SetVoiceMode", voiceModeNumber(nextMode))
        self.bridgeVoiceMode = nextMode
    end
end

function UI:ScheduleVoiceModeSync(delaySeconds, bumpRevision)
    local delay = tonumber(delaySeconds)
    if delay == nil or delay < 0 then
        delay = self.VOICE_MODE_DEBOUNCE
    end
    if bumpRevision ~= false then
        self.voiceModeRevision = (tonumber(self.voiceModeRevision) or 0) + 1
    end
    self.voiceModePendingSyncAt = P.Now() + delay
    if not P.state.capsReceived then
        self.voiceModeReason = "awaiting_caps"
    else
        self.voiceModeReason = "awaiting_sync"
    end
end

function UI:FlushVoiceModeSync()
    self.voiceModePendingSyncAt = nil
    if self.db == nil then
        self:InitDB()
    end
    if not P.state.capsReceived then
        return false
    end
    local mode = self.db.voiceMode
    if not isValidVoiceMode(mode) then
        mode = "both"
        self.db.voiceMode = mode
    end
    local hideBotChat = (self.db.hideBotChat == true)
    local activeScope = "say"
    if C.IsPttActive() and type(self.pttCapturedTarget) == "table" and isValidUiScope(self.pttCapturedTarget.scope) then
        activeScope = self.pttCapturedTarget.scope
    else
        local chatType = self:ResolveAutoChatTarget()
        activeScope = self:NormalizeScopeForProtocol(chatType)
        if not isValidUiScope(activeScope) then
            activeScope = "say"
        end
    end
    local revision = tonumber(self.voiceModeRevision) or 0
    local ok, reason = P.SendVoiceMode(mode, hideBotChat, activeScope, revision)
    if ok then
        self.voiceModeSentRevision = revision
        self.voiceModeSentAt = P.Now()
        self.voiceModeReason = "awaiting_ack"
        self:DebugChat("VoiceMode TX mode=" .. tostring(mode) .. " hideBotChat=" .. (hideBotChat and "1" or "0") .. " scope=" .. tostring(activeScope) .. " rev=" .. tostring(revision))
        if self.panel ~= nil and self.panel:IsShown() then
            self:Refresh()
        end
        return true
    end
    self.voiceModeReason = "send_failed"
    self:DebugChat("VoiceMode TX failed: " .. tostring(reason))
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
    return false
end

function UI:TickVoiceModePending()
    local pendingAt = self.voiceModePendingSyncAt
    if pendingAt == nil then
        return false
    end
    if P.Now() < pendingAt then
        return false
    end
    return self:FlushVoiceModeSync()
end

function UI:SetVoiceMode(mode)
    if self.db == nil then
        self:InitDB()
    end
    local nextMode = string.lower(tostring(mode or ""))
    if not isValidVoiceMode(nextMode) then
        self:Chat("Invalid voice mode. Use players, both, or bots.")
        return false
    end
    self.db.voiceMode = nextMode
    if not P.state.capsReceived then
        self:Chat("Voice mode requested: " .. voiceModeLabel(nextMode) .. " (awaiting server CAPS).")
    elseif not P.IsBotVoiceAllowedByServer() then
        self:Chat("Voice mode requested: " .. voiceModeLabel(nextMode) .. ". Server policy disallows bot voice; effective mode remains Players Only until server confirms.")
    else
        self:Chat("Voice mode requested: " .. voiceModeLabel(nextMode) .. ". Awaiting server confirmation.")
    end
    self:ScheduleVoiceModeSync(self.VOICE_MODE_DEBOUNCE, true)
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
    return true
end

function UI:CycleVoiceMode()
    if self.db == nil then
        self:InitDB()
    end
    local current = self.db.voiceMode
    if not isValidVoiceMode(current) then
        current = "both"
    end
    local nextIndex = 1
    for i = 1, table.getn(self.VOICE_MODE_LIST) do
        if self.VOICE_MODE_LIST[i] == current then
            if i >= table.getn(self.VOICE_MODE_LIST) then
                nextIndex = 1
            else
                nextIndex = i + 1
            end
            break
        end
    end
    self:SetVoiceMode(self.VOICE_MODE_LIST[nextIndex])
end

function UI:SetHideBotChat(checked)
    if self.db == nil then
        self:InitDB()
    end
    local nextHide = checked and true or false
    if self.db.hideBotChat == nextHide then
        return true
    end
    self.db.hideBotChat = nextHide
    self:Chat("Hide bot/NPC reply chat (proximity voice only): " .. (nextHide and "ON" or "OFF") .. ".")
    if self.db.voiceMode ~= "both" and self.db.voiceMode ~= "bots" then
        self:Chat("Saved preference for Players + Bots / Bots Only modes; it applies only to replies to your spoken voice.")
    end
    self:ScheduleVoiceModeSync(0, true)
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
    return true
end

function UI:SetShowMySpokenText(checked)
    if self.db == nil then
        self:InitDB()
    end
    local nextShow = checked and true or false
    if self.db.showMySpokenText == nextShow then
        return true
    end
    self.db.showMySpokenText = nextShow
    self:Chat("Show my spoken text in chat (local, no double reply): " .. (nextShow and "ON" or "OFF") .. ".")
    if self.db.voiceMode == "players" then
        self:Chat("Saved for Players + Bots / Bots Only modes (Players Only does not send your mic to bots).")
    elseif self.db.voiceMode == "bots" and not self.db.hideBotChat then
        self:Chat("Note: While Hide bot chat is OFF in Bots Only mode, your speech is sent straight to normal chat.")
    end
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
    return true
end

function UI:SendHello()
    local status = getBridgeStatusSafe()
    local caps = 0
    if status ~= nil then
        caps = caps + P.CAP_NATIVE_BRIDGE_B7272
        if bridgeComponentAvailable(status, "proximity") then
            caps = caps + P.CAP_PROXIMITY_OPUS
        end
        if bridgeComponentAvailable(status, "tts") then
            caps = caps + P.CAP_LOCAL_TTS_POCKET
        end
        if bridgeComponentAvailable(status, "stt") then
            caps = caps + P.CAP_LOCAL_STT_WHISPER
        end
        if status.spatialAudio ~= false then
            caps = caps + P.CAP_SPATIAL_AUDIO
            if HasBridgeMethod("UpdateTalkerSpatial") and P.CAP_SPATIAL_TTS ~= nil then
                caps = caps + P.CAP_SPATIAL_TTS
            end
        end
    end
    if self.db.cloudConsent then
        caps = caps + P.CAP_CLOUD_AUDIO_OPTIN
    end
    if P.CAP_SPEAKING_IND ~= nil then
        caps = caps + P.CAP_SPEAKING_IND
    end
    local ok, reason = P.SendHello(caps)
    if ok then
        self.helloCount = (self.helloCount or 0) + 1
        self:Chat("Handshake HELLO sent (caps=" .. tostring(caps) .. "). Awaiting server CAPS.")
    else
        self:Chat("Handshake HELLO could not be sent: " .. tostring(reason) .. ".")
    end
    self:Refresh()
end

function UI:RespondToPendingPrompt(accepted)
    local prompt = P.GetPendingPrompt()
    if prompt == nil then
        self:Chat("No pending command confirmation.")
        self:Refresh()
        return false
    end
    P.ClearPendingPrompt()
    local verdict = "declined"
    if accepted then
        verdict = "accepted"
    end
    if P.state.capsReceived then
        local ok, reason = P.SendCommandConfirm(prompt.promptId, accepted)
        if ok then
            self:Chat("Command '" .. safeChatText(prompt.intent) .. "' " .. verdict .. ".")
        else
            self:Chat("Could not send confirmation for '" .. safeChatText(prompt.intent) .. "': " .. tostring(reason) .. ".")
        end
    else
        self:Chat("Command '" .. safeChatText(prompt.intent) .. "' " .. verdict .. " locally, but server capabilities are missing.")
    end
    self:Refresh()
    return true
end

function UI:ResetPreferences()
    local def = defaultDB()
    self.db.muted = def.muted
    self.db.muteWhenMinimized = def.muteWhenMinimized
    self.db.fullDuplex = def.fullDuplex
    self.db.volume = def.volume
    self.db.cloudConsent = def.cloudConsent
    self.db.worldChatAudio = def.worldChatAudio
    self.db.scope = def.scope
    self.db.preferredPreset = def.preferredPreset
    self.db.voiceProfile = def.voiceProfile
    self.db.sttAction = def.sttAction
    self.db.sttLangMode = def.sttLangMode
    self.db.voiceMode = def.voiceMode
    self.db.hideBotChat = def.hideBotChat
    self.db.showMySpokenText = def.showMySpokenText
    self.db.proxHumanVoices = def.proxHumanVoices
    self.db.proxHumanVoicesCustom = def.proxHumanVoicesCustom
    self.db.spatialCustom = def.spatialCustom
    self.db.spatialMinRange = def.spatialMinRange
    self.db.spatialMaxRange = def.spatialMaxRange
    self.db.botsHearRadius = def.botsHearRadius
    self.db.spatialStereoPan = def.spatialStereoPan
    self.db.spatialIncludeParty = def.spatialIncludeParty
    self.db.showSpeakingIndicators = def.showSpeakingIndicators
    self.db.showSelfSpeakingIndicator = def.showSelfSpeakingIndicator
    self.db.showOverheadSpeakingIndicators = def.showOverheadSpeakingIndicators
    self.db.partyVoiceEnabled = def.partyVoiceEnabled
    self.db.selfVoiceEnabled = def.selfVoiceEnabled
    self.db.autoScope = def.autoScope
    self.db.subtitlesEnabled = def.subtitlesEnabled
    self.db.selfSubtitlesEnabled = def.selfSubtitlesEnabled
    self.db.chatSubtitlesEnabled = def.chatSubtitlesEnabled
    self.db.multiSubtitlesEnabled = def.multiSubtitlesEnabled
    self:ResetSubtitleLayout()
    self.voicePrefsPendingSyncAt = nil
    self.db.panelPoint = nil
    self.db.panelRelPoint = nil
    self.db.panelX = 0
    self.db.panelY = 0
    self.db.minimapAngle = def.minimapAngle
    self.db.minimapHide = def.minimapHide
    self.db.debug = def.debug
    C.CallBridge1("SetMuted", false)
    C.CallBridge1("SetMuteWhenMinimized", false)
    C.CallBridge1("SetFullDuplex", false)
    C.CallBridge1("SetVolume", def.volume)
    C.CallBridge1("SetDebug", def.debug)
    C.CallBridge1("SetScope", def.scope)
    C.CallBridge1("SetProfile", def.voiceProfile)
    C.CallBridge1("SetCloudConsent", false)
    if P.state.capsReceived then
        P.SendConsent(false)
        P.SendVoicePrefsReset()
        P.SendSttLang(def.sttLangMode)
        P.SendPartyVoice(true)
        P.SendSelfVoice(true)
        if P.IsHumanVoiceProximitySupported() and self.serverProxHuman ~= nil and not self.serverProxHuman.forcedGlobal then
            P.SendProxHuman(self.serverProxHuman.defaultEnabled)
        end
    end
    self:ApplyLocalSpatialPrefs()
    self:ScheduleVoiceModeSync(self.VOICE_MODE_DEBOUNCE, true)
    if self.panel ~= nil then
        self.panel:ClearAllPoints()
        self.panel:SetPoint("CENTER", UIParent, "CENTER", 0, 0)
    end
    self:UpdateMinimapButtonPosition()
    self:UpdateMinimapButtonState()
    self:Chat("Preferences reset. Cloud consent is OFF; mode preference is Hybrid; voice mode is Players + Bots.")
    self:Refresh()
end

function UI:PrintStatus()
    local eff = self:GetFallbackState()
    local policy = eff.policy
    local preset = policy.effectivePreset or "hybrid"
    if policy.capsReceived then
        local lockText = "authoritative"
        if policy.locked then
            lockText = "LOCKED BY SERVER"
        end
        self:Chat("Mode: " .. capitalize(preset) .. " (" .. lockText .. ").")
    else
        self:Chat("Mode: " .. capitalize(preset) .. " default; awaiting server CAPS.")
    end
    if eff.isFallback then
        self:Chat("Text fallback: YES - " .. table.concat(eff.reasons, "; "))
    else
        self:Chat("Text fallback: no.")
    end
    local _, gateReason, gateDetail = C.GetAudioGate(self.db.muted)
    self:Chat("Audio gate: " .. tostring(gateReason) .. (gateDetail ~= "" and (" (" .. tostring(gateDetail) .. ")") or "") .. ".")
    self:Chat("PTT: " .. (C.IsPttActive() and "LIVE" or "idle") .. " | Speech action: " .. sttActionLabel(self.db.sttAction) .. " | Muted: " .. (self.db.muted and "yes" or "no") .. " | Volume: " .. tostring(self.db.volume) .. "%.")
    self:Chat("Cloud consent: " .. (self.db.cloudConsent and "OPTED IN" or "OPTED OUT") .. " | Server requires opt-in: " .. (policy.cloudOptInRequired and "yes" or "no") .. ".")
    self:Chat("Voice mode: requested " .. voiceModeLabel(self.db.voiceMode) .. " | effective " .. voiceModeLabel(self.effectiveVoiceMode or "players") .. " (" .. safeChatText(self.voiceModeReason or "unknown") .. ") | hideBotChat: " .. (self.db.hideBotChat and "on" or "off") .. " (proximity voice only) | showMySpokenText: " .. (self.db.showMySpokenText and "on" or "off") .. " | ALLOW_BOT_VOICE: " .. (P.IsBotVoiceAllowedByServer() and "yes" or "no") .. ".")
    self:Chat("Selected mode: " .. voiceModeLabel(self.db.voiceMode) .. " - " .. voiceModeHelp(self.db.voiceMode))
    self:Chat("Mode guide - Players Only: " .. UI.VOICE_MODE_HELP.players)
    self:Chat("Mode guide - Players + Bots: " .. UI.VOICE_MODE_HELP.both)
    self:Chat("Mode guide - Bots Only: " .. UI.VOICE_MODE_HELP.bots)
end

function UI:PrintHelp()
    self:Chat("Twow Voice " .. self.VERSION .. " commands:")
    self:Chat("/twv - toggle panel")
    self:Chat("/twv ptt [on|off|toggle] - activate, release, or toggle Push-to-Talk")
    self:Chat("/twv stt [auto] - active Push-to-Talk speech routing (follows active chat)")
    self:Chat("/twv lang [primary|pair|auto] - set STT speech language mode (dual aliases pair)")
    self:Chat("/twv voice [players|both|bots] - show or request voice mode (server confirms effective mode)")
    self:Chat("/twv mytext [on|off] - show or hide your spoken text locally in Players + Bots mode")
    self:Chat("/twv human [on|off] - toggle human voices only for proximity / PTT replies")
    self:Chat("  Players Only: " .. UI.VOICE_MODE_HELP.players)
    self:Chat("  Players + Bots: " .. UI.VOICE_MODE_HELP.both)
    self:Chat("  Bots Only: " .. UI.VOICE_MODE_HELP.bots)
    self:Chat("/twv prox [on|off] - opt in or out of proximity player voice (.voice optin)")
    self:Chat("/twv status - concise status and text fallback state")
    self:Chat("/twv mute [on|off] - mute or unmute voice playback")
    self:Chat("/twv bgmute [on|off] - stop voice when WoW is minimized (default off)")
    self:Chat("/twv duplex [on|off] - keep voices playing during PTT (headset mode, default off)")
    self:Chat("/twv volume <0-100> - set Twow Voice volume")
    self:Chat("/twv range <max> [min] - live proximity max/full-volume yards (8-100 / 1-40)")
    self:Chat("/twv hear <1-100> - live bot hearing radius (clamped by server cap)")
    self:Chat("/twv pan [on|off] - toggle stereo L/R panning")
    self:Chat("/twv partyspatial [on|off] - toggle spatialized party bot/NPC voices")
    self:Chat("/twv party [on|off] - toggle party chat voice for bots/NPCs")
    self:Chat("/twv self [on|off] - toggle hearing your own typed chat voice")
    self:Chat("/twv indicators [on|off|self [on|off]|overhead [on|off]] - toggle speaking indicator icons")
    self:Chat("/twv prefs reset - revert proximity settings to server .conf defaults")
    self:Chat("/twv consent on|off - opt in or out of cloud audio")
    self:Chat("/twv scope <say|yell|party|raid|guild|officer|whisper|npc_say|npc_yell> | next")
    self:Chat("/twv mode [hybrid|cloud|custom] - show or request mode (server policy wins)")
    self:Chat("/twv profile [key|next] - show, set, or cycle voice profile")
    self:Chat("/twv hello - send protocol handshake to server")
    self:Chat("/twv diag - print diagnostics")
    self:Chat("/twv confirm | /twv decline - answer a pending spoken command prompt")
    self:Chat("/twv minimap [show|hide] - show, hide, or toggle the minimap button")
    self:Chat("/twv debug [on|off] - enable or disable verbose handshake/relay debug logs")
    self:Chat("/twv skip - stop and skip the current spoken line")
    self:Chat("/twv subtitles [on|off|toggle] - show/hide live subtitles")
    self:Chat("/twv selfsubtitles [on|off|toggle] - show/hide your own spoken/typed subtitles")
    self:Chat("/twv chatsubtitles [on|off|toggle] - show/hide subtitles for normal visible chat")
    self:Chat("/twv testsubtitle - show a sample movable subtitle box")
    self:Chat("/twv subtitlefont <10-24|+|-|reset> - set subtitle font size")
    self:Chat("/twv subtitlesize <width> [height] | reset - set subtitle box dimensions")
    self:Chat("/twv subtitleslock [on|off|toggle] - lock or unlock subtitle move & resize grip")
    self:Chat("/twv subtitlesreset - reset subtitle box position, size, font, and lock")
    self:Chat("/twv mutespeaker <name|guid> | /twv unmutespeaker <name|guid> | /twv mutedlist")
    self:Chat("/twv refresh | /twv reset | /twv hide")
end

function UI:SetDebug(enabled)
    local nextDebug = enabled and true or false
    if self.db == nil then
        self:InitDB()
    end
    self.db.debug = nextDebug
    C.CallBridge1("SetDebug", nextDebug)
    self:Chat("Debug logging " .. (nextDebug and "ENABLED (see chat + Logs\\twow-voice-bridge.log)." or "DISABLED."))
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
end

function UI:ToggleDebug()
    if self.db == nil then
        self:InitDB()
    end
    self:SetDebug(not self.db.debug)
end

function UI:PrintDiagnostics()
    local lines = self:BuildDiagnosticsLines()
    for i = 1, table.getn(lines) do
        self:Chat(lines[i])
    end
end

function UI:HandleSlash(msg)
    if self.db == nil then
        self:InitDB()
    end
    local raw = tostring(msg or "")
    local _, _, trimmed = string.find(raw, "^%s*(.-)%s*$")
    trimmed = trimmed or ""
    local _, _, cmdToken, rest = string.find(trimmed, "^(%S+)%s*(.*)$")
    if cmdToken == nil then
        self:Toggle()
        return
    end
    local cmd = string.lower(cmdToken)
    rest = string.lower(rest or "")
    local _, _, firstArg = string.find(rest, "^(%S+)")
    local arg = ""
    if firstArg ~= nil then
        arg = firstArg
    end

    if cmd == "help" then
        self:PrintHelp()
    elseif cmd == "show" or cmd == "open" then
        self:Show()
    elseif cmd == "hide" or cmd == "close" then
        self:Hide()
    elseif cmd == "status" then
        self:PrintStatus()
    elseif cmd == "ptt" then
        if arg == "on" or arg == "start" then
            self:SetPtt(true)
        elseif arg == "off" or arg == "stop" then
            self:SetPtt(false)
        else
            self:TogglePtt()
        end
    elseif cmd == "stt" then
        if arg == "" then
            self:CycleSttAction()
        else
            self:SetSttAction(arg)
        end
    elseif cmd == "lang" then
        if arg == "" then
            local srv = self.serverSttLang
            local effStr = (srv ~= nil and sttLangModeLabel(srv.effective)) or "awaiting server"
            self:Chat("STT language mode: requested " .. sttLangModeLabel(self.db.sttLangMode) .. " | effective " .. effStr .. ".")
        else
            self:SetSttLangMode(arg)
        end
    elseif cmd == "voice" then
        if arg == "" then
            self:Chat("Voice mode: requested " .. voiceModeLabel(self.db.voiceMode) .. " | effective " .. voiceModeLabel(self.effectiveVoiceMode or "players") .. " (" .. safeChatText(self.voiceModeReason or "unknown") .. ") | hideBotChat: " .. (self.db.hideBotChat and "on" or "off") .. " (proximity voice only) | showMySpokenText: " .. (self.db.showMySpokenText and "on" or "off") .. ".")
            self:Chat("Selected mode: " .. voiceModeLabel(self.db.voiceMode) .. " - " .. voiceModeHelp(self.db.voiceMode))
        else
            self:SetVoiceMode(arg)
        end
    elseif cmd == "mytext" then
        if arg == "on" then
            self:SetShowMySpokenText(true)
        elseif arg == "off" then
            self:SetShowMySpokenText(false)
        elseif arg == "" then
            self:SetShowMySpokenText(not self.db.showMySpokenText)
        else
            self:Chat("Usage: /twv mytext [on|off]")
        end
    elseif cmd == "human" then
        if arg == "on" then
            self:SetProxHumanVoices(true)
        elseif arg == "off" then
            self:SetProxHumanVoices(false)
        elseif arg == "" then
            local cur = self.db.proxHumanVoices and true or false
            if not self.db.proxHumanVoicesCustom and self.serverProxHuman ~= nil then
                cur = self.serverProxHuman.effective and true or false
            end
            self:SetProxHumanVoices(not cur)
        else
            self:Chat("Usage: /twv human [on|off]")
        end
    elseif cmd == "prox" then
        if arg == "off" then
            self:SendProximityOptIn(false)
        else
            self:SendProximityOptIn(true)
        end
    elseif cmd == "range" then
        local _, _, maxStr, minStr = string.find(rest, "^(%S+)%s*(%S*)")
        local maxYd = tonumber(maxStr)
        if maxYd == nil then
            local dMin, dMax, _, _, _, capMax = self:GetEffectiveSpatialDisplay()
            self:Chat("Proximity range: full " .. tostring(dMin) .. " yd | max " .. tostring(dMax) .. " yd (cap " .. tostring(capMax) .. " yd).")
        else
            self:SetSpatialMaxRange(maxYd)
            if minStr ~= nil and minStr ~= "" and tonumber(minStr) ~= nil then
                self:SetSpatialMinRange(tonumber(minStr))
            end
        end
    elseif cmd == "hear" then
        local hYd = tonumber(arg)
        if hYd == nil then
            local _, _, dHear, _, _, capMax = self:GetEffectiveSpatialDisplay()
            self:Chat("Bot hearing radius: " .. tostring(dHear) .. " yd (cap " .. tostring(capMax) .. " yd).")
        else
            self:SetBotsHearRadius(hYd)
        end
    elseif cmd == "pan" then
        if arg == "on" then
            self:SetSpatialStereoPan(true)
        elseif arg == "off" then
            self:SetSpatialStereoPan(false)
        else
            local _, _, _, dPan = self:GetEffectiveSpatialDisplay()
            self:SetSpatialStereoPan(not dPan)
        end
    elseif cmd == "partyspatial" then
        if arg == "on" then
            self:SetSpatialIncludeParty(true)
        elseif arg == "off" then
            self:SetSpatialIncludeParty(false)
        else
            local _, _, _, _, dParty = self:GetEffectiveSpatialDisplay()
            self:SetSpatialIncludeParty(not dParty)
        end
    elseif cmd == "party" then
        if arg == "on" then
            self:SetPartyVoiceEnabled(true)
        elseif arg == "off" then
            self:SetPartyVoiceEnabled(false)
        elseif arg == "" then
            self:SetPartyVoiceEnabled(not self.db.partyVoiceEnabled)
        else
            self:Chat("Usage: /twv party [on|off]")
        end
    elseif cmd == "self" then
        if arg == "on" then
            self:SetSelfVoiceEnabled(true)
        elseif arg == "off" then
            self:SetSelfVoiceEnabled(false)
        elseif arg == "" then
            self:SetSelfVoiceEnabled(not self.db.selfVoiceEnabled)
        else
            self:Chat("Usage: /twv self [on|off]")
        end
    elseif cmd == "indicators" or cmd == "ind" then
        local _, _, subCmd, subVal = string.find(rest, "^(%S+)%s*(%S*)")
        if subCmd == nil or subCmd == "" then
            self:Chat(
                "Speaking indicators: unitFrames=" .. (self.db.showSpeakingIndicators and "ON" or "OFF") ..
                " | self=" .. (self.db.showSelfSpeakingIndicator and "ON" or "OFF") ..
                " | overhead=" .. (self.db.showOverheadSpeakingIndicators and "ON" or "OFF") .. "."
            )
        elseif subCmd == "on" then
            self:SetShowSpeakingIndicators(true)
        elseif subCmd == "off" then
            self:SetShowSpeakingIndicators(false)
        elseif subCmd == "overhead" then
            if subVal == "on" then
                self:SetShowOverheadSpeakingIndicators(true)
            elseif subVal == "off" then
                self:SetShowOverheadSpeakingIndicators(false)
            else
                self:SetShowOverheadSpeakingIndicators(not self.db.showOverheadSpeakingIndicators)
            end
        elseif subCmd == "self" then
            if subVal == "on" then
                self:SetShowSelfSpeakingIndicator(true)
            elseif subVal == "off" then
                self:SetShowSelfSpeakingIndicator(false)
            else
                self:SetShowSelfSpeakingIndicator(not self.db.showSelfSpeakingIndicator)
            end
        else
            self:Chat("Usage: /twv indicators [on|off] | overhead [on|off] | self [on|off]")
        end
    elseif cmd == "prefs" then
        if arg == "reset" or arg == "default" then
            self:ResetSpatialPrefsToServer()
        else
            self:Chat("Usage: /twv prefs reset")
        end
    elseif cmd == "mode" then
        if arg == "" then
            self:CyclePreferredMode()
        else
            self:SetPreferredPreset(arg)
        end
    elseif cmd == "mute" then
        if arg == "on" then
            self:SetMuted(true)
        elseif arg == "off" then
            self:SetMuted(false)
        elseif arg == "" then
            self:ToggleMute()
        else
            self:Chat("Usage: /twv mute [on|off]")
        end
    elseif cmd == "bgmute" then
        if arg == "on" then
            self:SetMuteWhenMinimized(true)
        elseif arg == "off" then
            self:SetMuteWhenMinimized(false)
        elseif arg == "" then
            self:SetMuteWhenMinimized(not self.db.muteWhenMinimized)
        else
            self:Chat("Usage: /twv bgmute [on|off]")
        end
    elseif cmd == "duplex" then
        if arg == "on" then
            self:SetFullDuplex(true)
        elseif arg == "off" then
            self:SetFullDuplex(false)
        elseif arg == "" then
            self:SetFullDuplex(not self.db.fullDuplex)
        else
            self:Chat("Usage: /twv duplex [on|off]")
        end
    elseif cmd == "volume" then
        if arg == "" then
            self:Chat("Volume: " .. tostring(self.db.volume) .. "%. Usage: /twv volume <0-100>")
        else
            local value = tonumber(arg)
            if value == nil or value < 0 or value > 100 then
                self:Chat("Volume must be 0-100.")
            else
                self:SetVolume(value)
                self:Refresh()
                self:Chat("Volume: " .. tostring(self.db.volume) .. "%.")
            end
        end
    elseif cmd == "consent" then
        if arg == "on" or arg == "yes" or arg == "1" then
            self:SetCloudConsent(true)
        elseif arg == "off" or arg == "no" or arg == "0" then
            self:SetCloudConsent(false)
        elseif arg == "" then
            self:Chat("Cloud consent: " .. (self.db.cloudConsent and "OPTED IN" or "OPTED OUT") .. ". Usage: /twv consent on|off")
        else
            self:Chat("Usage: /twv consent on|off")
        end
    elseif cmd == "scope" then
        if arg == "" then
            self:Chat("Scope: " .. self.db.scope .. ". Valid: " .. table.concat(self.SCOPES, ", "))
        elseif arg == "next" then
            self:CycleScope()
        else
            self:SetScope(arg)
        end
    elseif cmd == "profile" then
        if arg == "" then
            self:Chat("Voice profile: " .. self.db.voiceProfile .. ". Options: " .. table.concat(self:GetProfileOptions(), ", "))
        elseif arg == "next" then
            self:CycleProfile()
        else
            self:SetProfile(arg)
        end
    elseif cmd == "target" then
        local targetName = "None"
        if type(UnitName) == "function" then
            local ok, name = pcall(UnitName, "target")
            if ok and name ~= nil and name ~= "" then
                targetName = tostring(name)
            end
        end
        self:Chat("Current target: " .. safeChatText(targetName))
    elseif cmd == "hello" or cmd == "handshake" then
        self:SendHello()
    elseif cmd == "debug" then
        if arg == "on" or arg == "1" or arg == "true" then
            self:SetDebug(true)
        elseif arg == "off" or arg == "0" or arg == "false" then
            self:SetDebug(false)
        else
            self:ToggleDebug()
        end
    elseif cmd == "diag" or cmd == "diagnostics" then
        self:PrintDiagnostics()
    elseif cmd == "confirm" or cmd == "yes" then
        self:RespondToPendingPrompt(true)
    elseif cmd == "decline" or cmd == "no" then
        self:RespondToPendingPrompt(false)
    elseif cmd == "refresh" then
        self:Refresh()
        self:Chat("State refreshed.")
    elseif cmd == "minimap" then
        if arg == "show" or arg == "on" then
            self:SetMinimapHidden(false)
        elseif arg == "hide" or arg == "off" then
            self:SetMinimapHidden(true)
        else
            self:SetMinimapHidden(not self.db.minimapHide)
        end
    elseif cmd == "skip" then
        self:SkipCurrentLine()
    elseif cmd == "subtitles" then
        if arg == "on" then
            self:SetSubtitlesEnabled(true)
        elseif arg == "off" then
            self:SetSubtitlesEnabled(false)
        else
            self:SetSubtitlesEnabled(not self.db.subtitlesEnabled)
        end
    elseif cmd == "selfsubtitles" then
        if arg == "on" then
            self:SetSelfSubtitlesEnabled(true)
        elseif arg == "off" then
            self:SetSelfSubtitlesEnabled(false)
        else
            self:SetSelfSubtitlesEnabled(not self.db.selfSubtitlesEnabled)
        end
    elseif cmd == "chatsubtitles" then
        if arg == "on" then
            self:SetChatSubtitlesEnabled(true)
        elseif arg == "off" then
            self:SetChatSubtitlesEnabled(false)
        else
            self:SetChatSubtitlesEnabled(not self.db.chatSubtitlesEnabled)
        end
    elseif cmd == "multisubtitles" then
        if arg == "on" then
            self:SetMultiSubtitlesEnabled(true)
        elseif arg == "off" then
            self:SetMultiSubtitlesEnabled(false)
        else
            self:SetMultiSubtitlesEnabled(not self.db.multiSubtitlesEnabled)
        end
    elseif cmd == "testsubtitle" then
        self:ShowSubtitleForLine("Sample Speaker 1", "", { text = "Multiple speakers stack one below the other without waiting!", scope = "party" })
        if self.db == nil or self.db.multiSubtitlesEnabled ~= false then
            self:ShowSubtitleForLine("Sample Speaker 2", "", { text = "Each speaker gets their own colored row and timer.", scope = "npc" })
        end
    elseif cmd == "subtitlesreset" then
        self:ResetSubtitleLayout()
        self:Chat("Subtitle window position, size, font, and lock reset to default.")
        self:Refresh()
    elseif cmd == "subtitlefont" then
        if arg == "reset" then
            self:SetSubtitleFontSize(12)
        elseif arg == "+" or arg == "up" then
            self:SetSubtitleFontSize((self.db.subtitleFontSize or 12) + 1)
        elseif arg == "-" or arg == "down" then
            self:SetSubtitleFontSize((self.db.subtitleFontSize or 12) - 1)
        elseif arg == "" then
            self:Chat("Subtitle font size: " .. tostring(self.db.subtitleFontSize or 12) .. " (range 10-24). Usage: /twv subtitlefont <10-24|+|-|reset>")
        else
            self:SetSubtitleFontSize(arg)
        end
    elseif cmd == "subtitlesize" then
        local _, _, wRaw, hRaw = string.find(trimmed, "^%S+%s+(%S+)%s*(%S*)$")
        if wRaw == "reset" then
            self.db.subtitleWidth = 480
            self.db.subtitleHeight = 0
            if self.subtitleFrame ~= nil then
                self.subtitleFrame:SetWidth(480)
            end
            self:ApplySubtitleLayout()
            self:Chat("Subtitle size reset to 480 x auto.")
        elseif wRaw == nil or wRaw == "" then
            local hText = (self.db.subtitleHeight and self.db.subtitleHeight > 0) and tostring(self.db.subtitleHeight) or "auto"
            self:Chat("Subtitle size: " .. tostring(self.db.subtitleWidth or 480) .. " x " .. hText .. ". Usage: /twv subtitlesize <260-1000> [0|48-360] | reset")
        else
            local hArg = (hRaw ~= nil and hRaw ~= "") and hRaw or nil
            self:SetSubtitleSize(wRaw, hArg)
        end
    elseif cmd == "subtitleslock" then
        if arg == "on" or arg == "lock" then
            self:SetSubtitlesLocked(true)
        elseif arg == "off" or arg == "unlock" then
            self:SetSubtitlesLocked(false)
        else
            self:SetSubtitlesLocked(not self.db.subtitlesLocked)
        end
    elseif cmd == "mutespeaker" then
        local _, _, targetRaw = string.find(trimmed, "^%S+%s+(.+)$")
        if targetRaw == nil or targetRaw == "" then
            self:Chat("Usage: /twv mutespeaker <name|guid>")
        else
            self:MuteSpeaker(targetRaw, true)
        end
    elseif cmd == "unmutespeaker" then
        local _, _, targetRaw = string.find(trimmed, "^%S+%s+(.+)$")
        if targetRaw == nil or targetRaw == "" then
            self:Chat("Usage: /twv unmutespeaker <name|guid>")
        else
            self:MuteSpeaker(targetRaw, false)
        end
    elseif cmd == "mutedlist" then
        self:PrintMutedSpeakers()
    elseif cmd == "reset" then
        self:ResetPreferences()
    else
        self:Chat("Unknown command '/twv " .. safeChatText(cmd) .. "'. Use /twv help.")
    end
end

function UI:InitStaticPopups()
    if self.staticPopupsInitialized then
        return
    end
    if type(StaticPopupDialogs) ~= "table" then
        return
    end
    StaticPopupDialogs["TWOWVOICE_CMD_CONFIRM"] = {
        text = "Confirm pending spoken bot command? Confirm allows the pending action; Decline cancels it.",
        button1 = "Confirm",
        button2 = "Decline",
        timeout = 0,
        whileDead = false,
        hideOnEscape = true,
        OnAccept = function()
            UI:RespondToPendingPrompt(true)
        end,
        OnCancel = function()
            UI:RespondToPendingPrompt(false)
        end,
    }
    self.staticPopupsInitialized = true
end

function UI:OnCapsReceived(snapshot)
    local policy = snapshot or P.GetPolicySnapshot()
    local signature = tostring(policy.effectivePreset) .. "|" .. tostring(policy.policyFlags) .. "|" .. tostring(policy.voiceCatalogVersion) .. "|" .. tostring(policy.cloudOptInRequired)
    if self.lastCapsSignature ~= signature then
        self.lastCapsSignature = signature
        local text = "Server voice policy: " .. capitalize(policy.effectivePreset) .. " (catalog " .. tostring(policy.voiceCatalogVersion) .. ")"
        if policy.locked then
            text = text .. " [LOCKED BY SERVER]"
        end
        if P.IsPolicyTextOnly() then
            text = text .. " [TEXT ONLY]"
        end
        self:Chat(text .. ".")
    end
    C.CallBridge1("OnPolicy", policy)
    if not policy.capsReceived or not P.IsBotVoiceAllowedByServer() then
        local gateReason = "awaiting_caps"
        if policy.capsReceived then
            gateReason = "bot_voice_disabled"
        end
        self:ApplyEffectiveVoiceMode("players", gateReason, false)
    elseif self.effectiveVoiceMode == "players" and (self.voiceModeReason == "awaiting_caps" or self.voiceModeReason == "bot_voice_disabled") then
        self.voiceModeReason = "awaiting_ack"
    end
    self:ScheduleVoiceModeSync(self.VOICE_MODE_CAPS_DELAY, true)
    self:Refresh()
end

function UI:OnLineReceived(line)
    if type(line) ~= "table" then
        return
    end
    local soundOnly = hasBitFlag(line.flags, P.LINE_FLAG_SOUND_ONLY)
    if P.state.protocolMismatch or not P.state.capsReceived then
        if soundOnly then
            P.SendPlayAck(line.msgId, "fail")
        end
        return
    end
    if P.IsLineExpired(line) then
        if soundOnly then
            P.SendPlayAck(line.msgId, "fail")
        end
        if self.panel ~= nil and self.panel:IsShown() then
            self:Refresh()
        end
        return
    end
    if line.scope == "world" and not P.IsWorldChatAudioEnabled() then
        if soundOnly then
            P.SendPlayAck(line.msgId, "fail")
        end
        return
    end
    local status = getBridgeStatusSafe()
    local gateOk, gateReason = C.GetAudioGate(self.db.muted, status)
    line.gateOk = gateOk
    line.gateReason = gateReason
    local bridge = C.GetNativeBridge()
    local bridgeReady = (bridge ~= nil) and (status ~= nil) and (status.ready ~= false) and (status.textOnly ~= true) and (status.muted ~= true) and (self.db.muted ~= true)
    if not gateOk or not bridgeReady then
        if soundOnly then
            P.SendPlayAck(line.msgId, "fail")
        end
        if self.panel ~= nil and self.panel:IsShown() then
            self:Refresh(status)
        end
        return
    end
    local speakerGuid = ""
    if type(line.speakerGuid) == "string" then
        speakerGuid = self:NormalizeSpeakerKey(line.speakerGuid)
    end
    local speakerName = self:ResolveSpeakerNameForGuid(speakerGuid)
    if self:IsSpeakerMuted(speakerGuid, speakerName) then
        if soundOnly then
            P.SendPlayAck(line.msgId, "fail")
        end
        return
    end
    if soundOnly then
        self:ShowSubtitleForLine(speakerName, speakerGuid, line)
        local okCall, delivered = C.CallBridge1("DeliverLine", line)
        if okCall and delivered ~= false and delivered ~= nil then
            P.SendPlayAck(line.msgId, "start")
        else
            P.SendPlayAck(line.msgId, "fail")
        end
    else
        self:ShowSubtitleForLine(speakerName, speakerGuid, line)
        C.CallBridge1("DeliverLine", line)
    end
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh(status)
    end
end

function UI:OnCancelReceived(target, reason)
    local ok, callReason = C.CallBridge2("CancelLine", target, reason)
    if not ok and callReason == "no_function" then
        C.CancelOurTts("server_cancel")
    end
    self:HideSubtitle()
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
end

function UI:NormalizeSpeakerKey(raw)
    if type(raw) ~= "string" then
        return ""
    end
    local _, _, trimmed = string.find(string.lower(raw), "^%s*(.-)%s*$")
    local s = trimmed or ""
    if s == "" then
        return ""
    end
    -- Strip optional 0x prefix and leading zeros for pure hex GUIDs so "0x005" matches "5".
    if string.sub(s, 1, 2) == "0x" then
        local rest = string.sub(s, 3)
        if string.find(rest, "^[0-9a-f]+$") ~= nil then
            local _, _, stripped = string.find(rest, "^0*(.+)$")
            return stripped or "0"
        end
    elseif string.find(s, "^[0-9a-f]+$") ~= nil then
        local _, _, stripped = string.find(s, "^0*(.+)$")
        return stripped or "0"
    end
    return s
end

function UI:ResolveSpeakerNameForGuid(guid)
    local key = self:NormalizeSpeakerKey(guid)
    if key == "" then
        return ""
    end
    if self.knownSpeakerNames ~= nil then
        local cached = self.knownSpeakerNames[key]
        if type(cached) == "string" and cached ~= "" then
            return cached
        end
    end
    if self.talkerMap ~= nil then
        for _, entry in pairs(self.talkerMap) do
            if type(entry) == "table" and type(entry.name) == "string" and entry.name ~= "" then
                if self:NormalizeSpeakerKey(entry.guid) == key then
                    self:RememberSpeakerName(key, entry.name)
                    return entry.name
                end
            end
        end
    end
    if self.speaking2dMap ~= nil then
        for k, entry in pairs(self.speaking2dMap) do
            if type(entry) == "table" and type(entry.name) == "string" and entry.name ~= "" then
                if self:NormalizeSpeakerKey(k) == key then
                    self:RememberSpeakerName(key, entry.name)
                    return entry.name
                end
            end
        end
    end
    return ""
end

function UI:RememberSpeakerName(guid, name)
    if type(guid) ~= "string" or guid == "" or type(name) ~= "string" or name == "" then
        return
    end
    local key = self:NormalizeSpeakerKey(guid)
    if key == "" then
        return
    end
    if self.knownSpeakerNames == nil then
        self.knownSpeakerNames = {}
    end
    if self.knownSpeakerNames[key] == nil then
        local count = 0
        for _ in pairs(self.knownSpeakerNames) do
            count = count + 1
        end
        if count >= 256 then
            self.knownSpeakerNames = {}
        end
    end
    self.knownSpeakerNames[key] = name
    if self.subtitleEntries ~= nil then
        local updatedAny = false
        for i = 1, table.getn(self.subtitleEntries) do
            local entry = self.subtitleEntries[i]
            if type(entry) == "table" and entry.guid == key then
                entry.label = name
                entry.muteKey = name
                updatedAny = true
            end
        end
        if updatedAny then
            self.currentSubtitleSpeaker = name
            self:RenderSubtitles()
        end
    end
end

function UI:IsSpeakerMuted(guid, name)
    if self.db == nil or type(self.db.mutedSpeakers) ~= "table" then
        return false
    end
    local list = self.db.mutedSpeakers
    local gKey = self:NormalizeSpeakerKey(guid)
    if gKey ~= "" and list[gKey] then
        return true
    end
    if type(name) == "string" and name ~= "" and list[string.lower(name)] then
        return true
    end
    return false
end

function UI:MuteSpeaker(target, muted)
    if self.db == nil then
        self:InitDB()
    end
    if type(self.db.mutedSpeakers) ~= "table" then
        self.db.mutedSpeakers = {}
    end
    local key = self:NormalizeSpeakerKey(tostring(target or ""))
    if key == "" then
        return false
    end
    if muted then
        self.db.mutedSpeakers[key] = true
        self:Chat("Muted speaker: " .. safeChatText(key))
    else
        self.db.mutedSpeakers[key] = nil
        self:Chat("Unmuted speaker: " .. safeChatText(key))
    end
    return true
end

function UI:PrintMutedSpeakers()
    if self.db == nil or type(self.db.mutedSpeakers) ~= "table" then
        self:Chat("No speakers muted.")
        return
    end
    local count = 0
    local names = ""
    for k, v in pairs(self.db.mutedSpeakers) do
        if v then
            count = count + 1
            if names ~= "" then
                names = names .. ", "
            end
            names = names .. safeChatText(tostring(k))
        end
    end
    if count == 0 then
        self:Chat("No speakers muted.")
    else
        self:Chat("Muted speakers (" .. tostring(count) .. "): " .. names)
    end
end

local SUBTITLE_SCOPE_COLORS = {
    say = { 0.95, 0.90, 0.65 },
    yell = { 1.00, 0.25, 0.25 },
    party = { 0.66, 0.66, 1.00 },
    raid = { 1.00, 0.50, 0.00 },
    whisper = { 1.00, 0.50, 1.00 },
    guild = { 0.25, 1.00, 0.25 },
    npc = { 0.95, 0.80, 0.25 },
}

local function subtitleScopeFromEvent(eventName)
    if eventName == "CHAT_MSG_YELL" or eventName == "CHAT_MSG_MONSTER_YELL" then
        return "yell"
    elseif eventName == "CHAT_MSG_PARTY" or eventName == "CHAT_MSG_MONSTER_PARTY" then
        return "party"
    elseif eventName == "CHAT_MSG_RAID" or eventName == "CHAT_MSG_RAID_LEADER" then
        return "raid"
    elseif eventName == "CHAT_MSG_WHISPER" then
        return "whisper"
    elseif eventName == "CHAT_MSG_GUILD" then
        return "guild"
    elseif eventName == "CHAT_MSG_MONSTER_SAY" or eventName == "CHAT_MSG_MONSTER_WHISPER" or eventName == "CHAT_MSG_MONSTER_EMOTE" then
        return "npc"
    end
    return "say"
end

function UI:SaveSubtitlePosition()
    if self.subtitleFrame == nil or self.db == nil then
        return
    end
    local point, _, relPoint, x, y = self.subtitleFrame:GetPoint(1)
    if point ~= nil then
        self.db.subtitlePoint = point
        self.db.subtitleRelPoint = relPoint or point
        self.db.subtitleX = tonumber(x) or 0
        self.db.subtitleY = tonumber(y) or 140
    end
end

function UI:SaveSubtitleGeometry()
    if self.subtitleFrame == nil or self.db == nil then
        return
    end
    self:SaveSubtitlePosition()
    local w = math.floor((tonumber(self.subtitleFrame:GetWidth()) or 480) + 0.5)
    if w < 260 then
        w = 260
    elseif w > 1000 then
        w = 1000
    end
    self.db.subtitleWidth = w
    local h = math.floor((tonumber(self.subtitleFrame:GetHeight()) or 48) + 0.5)
    if h < 48 then
        h = 48
    elseif h > 360 then
        h = 360
    end
    self.db.subtitleHeight = h
end

function UI:ApplySubtitleLockState()
    if self.subtitleFrame == nil then
        return
    end
    local locked = (self.db ~= nil and self.db.subtitlesLocked) and true or false
    if self.subtitleFrame.resizeGrip ~= nil then
        if locked then
            self.subtitleFrame.resizeGrip:Hide()
        else
            self.subtitleFrame.resizeGrip:Show()
        end
    end
end

function UI:UpdateSubtitleRowWidths(frameWidth)
    local f = self.subtitleFrame
    if f == nil or f.rows == nil then
        return
    end
    local w = tonumber(frameWidth) or tonumber(f:GetWidth()) or 480
    local textW = w - 20
    if textW < 120 then
        textW = 120
    end
    for i = 1, self.MAX_SUBTITLE_LINES do
        local row = f.rows[i]
        if row ~= nil then
            if row.speakerText ~= nil then
                row.speakerText:SetWidth(textW)
            end
            if row.bodyText ~= nil then
                row.bodyText:SetWidth(textW)
            end
        end
    end
end

function UI:ApplySubtitleLayout()
    local f = self.subtitleFrame
    if f == nil then
        return
    end
    local w = 480
    local fontSize = 12
    if self.db ~= nil then
        w = tonumber(self.db.subtitleWidth) or 480
        if w < 260 then
            w = 260
        elseif w > 1000 then
            w = 1000
        end
        fontSize = tonumber(self.db.subtitleFontSize) or 12
        if fontSize < 10 then
            fontSize = 10
        elseif fontSize > 24 then
            fontSize = 24
        end
    end
    if not f.isResizing then
        f:SetWidth(w)
    end
    self:UpdateSubtitleRowWidths(f:GetWidth())
    if f.rows ~= nil then
        for i = 1, self.MAX_SUBTITLE_LINES do
            local row = f.rows[i]
            if row ~= nil then
                if row.speakerText ~= nil then
                    local spFont, _, spFlags = row.speakerText:GetFont()
                    row.speakerText:SetFont(spFont or "Fonts\\FRIZQT__.TTF", fontSize, spFlags)
                end
                if row.bodyText ~= nil then
                    local bdFont, _, bdFlags = row.bodyText:GetFont()
                    row.bodyText:SetFont(bdFont or "Fonts\\FRIZQT__.TTF", fontSize, bdFlags)
                end
            end
        end
    end
    self:ApplySubtitleLockState()
    if f:IsShown() then
        self:RenderSubtitles()
    end
end

function UI:ResetSubtitleLayout()
    local def = defaultDB()
    if self.db ~= nil then
        self.db.subtitlePoint = nil
        self.db.subtitleRelPoint = nil
        self.db.subtitleX = def.subtitleX
        self.db.subtitleY = def.subtitleY
        self.db.subtitleWidth = def.subtitleWidth
        self.db.subtitleHeight = def.subtitleHeight
        self.db.subtitleFontSize = def.subtitleFontSize
        self.db.subtitlesLocked = def.subtitlesLocked
    end
    if self.subtitleFrame ~= nil then
        self.subtitleFrame:ClearAllPoints()
        self.subtitleFrame:SetPoint("BOTTOM", UIParent, "BOTTOM", 0, def.subtitleY)
        self.subtitleFrame:SetWidth(def.subtitleWidth)
        self.subtitleFrame:SetHeight(48)
        self:ApplySubtitleLayout()
    end
end

function UI:ResetSubtitlePosition()
    self:ResetSubtitleLayout()
end

UI.MAX_SUBTITLE_LINES = 4
UI.subtitleEntries = {}

function UI:EchoFakeNormalChat(playerName, text, chatType)
    local frame = DEFAULT_CHAT_FRAME
    if frame == nil or type(frame.AddMessage) ~= "function" then
        return
    end
    local safeMsg = safeChatText(text)
    local name = safeChatText(playerName or "You")
    local kind = string.upper(tostring(chatType or "SAY"))
    local r, g, b = 1.0, 1.0, 1.0
    local info = nil
    if type(ChatTypeInfo) == "table" then
        info = ChatTypeInfo[kind]
    end
    local formatted = name .. " says: " .. safeMsg
    if kind == "PARTY" then
        r, g, b = 0.667, 0.667, 1.0
        formatted = "[Party] [" .. name .. "]: " .. safeMsg
    elseif kind == "YELL" then
        r, g, b = 1.0, 0.25, 0.25
        formatted = name .. " yells: " .. safeMsg
    elseif kind == "RAID" or kind == "RAID_WARNING" then
        r, g, b = 1.0, 0.498, 0.0
        formatted = "[Raid] [" .. name .. "]: " .. safeMsg
    elseif kind == "GUILD" then
        r, g, b = 0.25, 1.0, 0.25
        formatted = "[Guild] [" .. name .. "]: " .. safeMsg
    elseif kind == "OFFICER" then
        r, g, b = 0.25, 0.75, 0.25
        formatted = "[Officer] [" .. name .. "]: " .. safeMsg
    elseif kind == "WHISPER" then
        r, g, b = 1.0, 0.5, 1.0
        formatted = "To [" .. name .. "]: " .. safeMsg
    end
    if type(info) == "table" and type(info.r) == "number" and type(info.g) == "number" and type(info.b) == "number" then
        r, g, b = info.r, info.g, info.b
    end
    frame:AddMessage(formatted, r, g, b)
end

function UI:GetOrCreateSubtitleFrame()
    if self.subtitleFrame ~= nil then
        return self.subtitleFrame
    end
    local savedW = 480
    local savedH = 0
    if self.db ~= nil then
        savedW = tonumber(self.db.subtitleWidth) or 480
        if savedW < 260 then
            savedW = 260
        elseif savedW > 1000 then
            savedW = 1000
        end
        savedH = tonumber(self.db.subtitleHeight) or 0
        if savedH <= 0 then
            savedH = 0
        elseif savedH < 48 then
            savedH = 48
        elseif savedH > 360 then
            savedH = 360
        end
    end
    local f = CreateFrame("Frame", "TwowVoiceSubtitleFrame", UIParent)
    f:SetWidth(savedW)
    f:SetHeight(savedH > 0 and savedH or 48)
    f:ClearAllPoints()
    if self.db ~= nil and type(self.db.subtitlePoint) == "string" and self.db.subtitlePoint ~= "" then
        f:SetPoint(self.db.subtitlePoint, UIParent, self.db.subtitleRelPoint or self.db.subtitlePoint, self.db.subtitleX or 0, self.db.subtitleY or 140)
    else
        f:SetPoint("BOTTOM", UIParent, "BOTTOM", 0, 140)
    end
    f:SetFrameStrata("MEDIUM")
    f:SetMovable(true)
    if f.SetResizable ~= nil then
        f:SetResizable(true)
    end
    if f.SetMinResize ~= nil then
        f:SetMinResize(260, 48)
    end
    if f.SetMaxResize ~= nil then
        f:SetMaxResize(1000, 360)
    end
    if f.SetClampedToScreen ~= nil then
        f:SetClampedToScreen(true)
    end
    f:EnableMouse(true)
    f:RegisterForDrag("LeftButton")
    f:SetBackdrop({
        bgFile = "Interface\\Tooltips\\UI-Tooltip-Background",
        edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
        tile = true,
        tileSize = 16,
        edgeSize = 12,
        insets = { left = 3, right = 3, top = 3, bottom = 3 },
    })
    f:SetBackdropColor(0.05, 0.05, 0.08, 0.88)
    f:SetBackdropBorderColor(0.65, 0.55, 0.3, 0.9)
    f.rows = {}
    local textWidth = savedW - 20
    if textWidth < 120 then
        textWidth = 120
    end
    for i = 1, self.MAX_SUBTITLE_LINES do
        local row = {}
        local yTop = -8 - (i - 1) * 34
        local title = f:CreateFontString(nil, "OVERLAY", "GameFontNormalSmall")
        title:SetPoint("TOPLEFT", f, "TOPLEFT", 10, yTop)
        title:SetWidth(textWidth)
        title:SetJustifyH("LEFT")
        title:SetTextColor(1.0, 0.82, 0.2)
        title:Hide()
        row.speakerText = title
        local body = f:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        body:SetPoint("TOPLEFT", f, "TOPLEFT", 10, yTop - 13)
        body:SetWidth(textWidth)
        body:SetJustifyH("LEFT")
        body:SetTextColor(0.95, 0.95, 0.95)
        body:Hide()
        row.bodyText = body
        f.rows[i] = row
    end
    f.speakerText = f.rows[1].speakerText
    f.bodyText = f.rows[1].bodyText

    local grip = CreateFrame("Button", nil, f)
    grip:SetWidth(16)
    grip:SetHeight(16)
    grip:SetPoint("BOTTOMLEFT", f, "BOTTOMLEFT", 3, 3)
    grip:EnableMouse(true)
    if grip.SetFrameLevel ~= nil and f.GetFrameLevel ~= nil then
        grip:SetFrameLevel(f:GetFrameLevel() + 2)
    end
    local gripBg = grip:CreateTexture(nil, "BACKGROUND")
    gripBg:SetAllPoints(grip)
    gripBg:SetTexture(0.08, 0.08, 0.12, 0.72)
    local gripV = grip:CreateTexture(nil, "OVERLAY")
    gripV:SetWidth(2)
    gripV:SetHeight(12)
    gripV:SetPoint("BOTTOMLEFT", grip, "BOTTOMLEFT", 1, 1)
    gripV:SetTexture(0.95, 0.82, 0.35, 0.92)
    local gripH = grip:CreateTexture(nil, "OVERLAY")
    gripH:SetWidth(12)
    gripH:SetHeight(2)
    gripH:SetPoint("BOTTOMLEFT", grip, "BOTTOMLEFT", 1, 1)
    gripH:SetTexture(0.95, 0.82, 0.35, 0.92)
    local gripDot1 = grip:CreateTexture(nil, "OVERLAY")
    gripDot1:SetWidth(2)
    gripDot1:SetHeight(2)
    gripDot1:SetPoint("BOTTOMLEFT", grip, "BOTTOMLEFT", 5, 5)
    gripDot1:SetTexture(0.95, 0.82, 0.35, 0.92)
    local gripDot2 = grip:CreateTexture(nil, "OVERLAY")
    gripDot2:SetWidth(2)
    gripDot2:SetHeight(2)
    gripDot2:SetPoint("BOTTOMLEFT", grip, "BOTTOMLEFT", 8, 5)
    gripDot2:SetTexture(0.95, 0.82, 0.35, 0.92)
    local gripDot3 = grip:CreateTexture(nil, "OVERLAY")
    gripDot3:SetWidth(2)
    gripDot3:SetHeight(2)
    gripDot3:SetPoint("BOTTOMLEFT", grip, "BOTTOMLEFT", 5, 8)
    gripDot3:SetTexture(0.95, 0.82, 0.35, 0.92)
    grip:SetAlpha(0.85)
    grip:SetScript("OnEnter", function()
        this:SetAlpha(1.0)
        if GameTooltip ~= nil then
            GameTooltip:SetOwner(this, "ANCHOR_TOPLEFT")
            GameTooltip:ClearLines()
            GameTooltip:AddLine("Resize Subtitle Box", 1, 0.85, 0.4)
            GameTooltip:AddLine("Drag to resize width & height.", 0.9, 0.9, 0.9, 1)
            GameTooltip:Show()
        end
    end)
    grip:SetScript("OnLeave", function()
        this:SetAlpha(0.85)
        if GameTooltip ~= nil then
            GameTooltip:Hide()
        end
    end)
    grip:SetScript("OnMouseDown", function()
        if arg1 == "LeftButton" then
            if UI.db ~= nil and UI.db.subtitlesLocked then
                return
            end
            f.isResizing = true
            f:StartSizing("BOTTOMLEFT")
        end
    end)
    grip:SetScript("OnMouseUp", function()
        if f.isResizing then
            f.isResizing = false
            f:StopMovingOrSizing()
            UI:SaveSubtitleGeometry()
            UI:ApplySubtitleLayout()
        end
    end)
    grip:SetScript("OnHide", function()
        if f.isResizing then
            f.isResizing = false
            f:StopMovingOrSizing()
        end
    end)
    f.resizeGrip = grip

    f:SetScript("OnSizeChanged", function()
        UI:UpdateSubtitleRowWidths(this:GetWidth())
    end)
    f:SetScript("OnDragStart", function()
        if UI.db ~= nil and UI.db.subtitlesLocked then
            return
        end
        this:StartMoving()
    end)
    f:SetScript("OnDragStop", function()
        this:StopMovingOrSizing()
        UI:SaveSubtitlePosition()
    end)
    f:SetScript("OnMouseUp", function()
        if arg1 == "RightButton" then
            if type(IsShiftKeyDown) == "function" and IsShiftKeyDown() and UI.currentSubtitleSpeaker ~= nil and UI.currentSubtitleSpeaker ~= "" then
                UI:MuteSpeaker(UI.currentSubtitleSpeaker, true)
                UI:HideSubtitle()
            else
                UI:SkipCurrentLine()
            end
        end
    end)
    f:Hide()
    self.subtitleFrame = f
    self:ApplySubtitleLayout()
    return f
end

function UI:RenderSubtitles()
    local entries = self.subtitleEntries
    local hasEntries = (entries ~= nil and table.getn(entries) > 0)
    local unlockedPreview = (not hasEntries) and self.db ~= nil and self.db.subtitlesEnabled and (not self.db.subtitlesLocked)
    if not hasEntries and not unlockedPreview then
        self:HideSubtitle(true)
        return
    end
    local f = self:GetOrCreateSubtitleFrame()
    if unlockedPreview then
        local fontSize = (self.db ~= nil and tonumber(self.db.subtitleFontSize)) or 12
        if fontSize < 10 then
            fontSize = 10
        elseif fontSize > 24 then
            fontSize = 24
        end
        local speakerOffset = math.max(13, fontSize + 3)
        local minRowHeight = math.max(34, fontSize * 2 + 12)
        self.currentSubtitleSpeaker = ""
        self.currentSubtitleGuid = ""
        self.currentSubtitleTextLower = ""
        local previewCol = SUBTITLE_SCOPE_COLORS.npc
        f:SetBackdropBorderColor(previewCol[1], previewCol[2], previewCol[3], 0.95)
        self:UpdateSubtitleRowWidths(f:GetWidth())
        local row1 = f.rows[1]
        if row1 ~= nil then
            row1.speakerText:ClearAllPoints()
            row1.speakerText:SetPoint("TOPLEFT", f, "TOPLEFT", 10, -8)
            row1.speakerText:SetTextColor(previewCol[1], previewCol[2], previewCol[3])
            row1.speakerText:SetText("Subtitles (unlocked)")
            row1.bodyText:ClearAllPoints()
            row1.bodyText:SetPoint("TOPLEFT", f, "TOPLEFT", 10, -8 - speakerOffset)
            row1.bodyText:SetText("Drag to move | bottom-left grip to resize")
            row1.speakerText:Show()
            row1.bodyText:Show()
            local bodyH = 0
            if row1.bodyText.GetHeight ~= nil then
                bodyH = tonumber(row1.bodyText:GetHeight()) or 0
            end
            local rowH = math.max(minRowHeight, speakerOffset + bodyH + 6)
            local autoHeight = math.max(48, rowH + 16)
            local savedMinHeight = (self.db ~= nil and tonumber(self.db.subtitleHeight)) or 0
            if savedMinHeight <= 0 then
                savedMinHeight = 0
            end
            if not f.isResizing then
                f:SetHeight(math.max(autoHeight, savedMinHeight))
            end
        end
        for i = 2, self.MAX_SUBTITLE_LINES do
            local r = f.rows[i]
            if r ~= nil then
                r.speakerText:Hide()
                r.bodyText:Hide()
            end
        end
        self:ApplySubtitleLockState()
        f:Show()
        return
    end
    local count = table.getn(entries)
    if count > self.MAX_SUBTITLE_LINES then
        count = self.MAX_SUBTITLE_LINES
    end
    local fontSize = (self.db ~= nil and tonumber(self.db.subtitleFontSize)) or 12
    if fontSize < 10 then
        fontSize = 10
    elseif fontSize > 24 then
        fontSize = 24
    end
    local speakerOffset = math.max(13, fontSize + 3)
    local minRowHeight = math.max(34, fontSize * 2 + 12)
    local latest = entries[count]
    local latestCol = (latest ~= nil and latest.col) or SUBTITLE_SCOPE_COLORS.npc
    f:SetBackdropBorderColor(latestCol[1], latestCol[2], latestCol[3], 0.95)
    self:UpdateSubtitleRowWidths(f:GetWidth())
    local yCursor = -8
    for i = 1, self.MAX_SUBTITLE_LINES do
        local row = f.rows[i]
        if i <= count then
            local e = entries[i]
            local col = e.col or SUBTITLE_SCOPE_COLORS.npc
            row.speakerText:ClearAllPoints()
            row.speakerText:SetPoint("TOPLEFT", f, "TOPLEFT", 10, yCursor)
            row.speakerText:SetTextColor(col[1], col[2], col[3])
            row.speakerText:SetText(safeChatText(e.label))
            row.bodyText:ClearAllPoints()
            row.bodyText:SetPoint("TOPLEFT", f, "TOPLEFT", 10, yCursor - speakerOffset)
            row.bodyText:SetText(safeChatText(e.text))
            row.speakerText:Show()
            row.bodyText:Show()
            local bodyH = 0
            if row.bodyText.GetHeight ~= nil then
                bodyH = tonumber(row.bodyText:GetHeight()) or 0
            end
            local rowH = math.max(minRowHeight, speakerOffset + bodyH + 6)
            yCursor = yCursor - rowH
        else
            row.speakerText:Hide()
            row.bodyText:Hide()
        end
    end
    local autoHeight = math.max(48, math.abs(yCursor) + 8)
    local savedMinHeight = (self.db ~= nil and tonumber(self.db.subtitleHeight)) or 0
    if savedMinHeight <= 0 then
        savedMinHeight = 0
    end
    local finalHeight = math.max(autoHeight, savedMinHeight)
    if not f.isResizing then
        f:SetHeight(finalHeight)
    end
    self:ApplySubtitleLockState()
    f:Show()
end

function UI:HideSubtitle(forceHide)
    self.subtitleExpiresAt = 0
    self.subtitleEntries = {}
    self.currentSubtitleSpeaker = ""
    self.currentSubtitleGuid = ""
    self.currentSubtitleTextLower = ""
    if not forceHide and self.db ~= nil and self.db.subtitlesEnabled and (not self.db.subtitlesLocked) then
        self:RenderSubtitles()
        return
    end
    if self.subtitleFrame ~= nil then
        self.subtitleFrame:Hide()
    end
end

local function stripWowMarkupForSubtitle(raw)
    if type(raw) ~= "string" or raw == "" then
        return ""
    end
    local s = raw
    s = string.gsub(s, "|c%x%x%x%x%x%x%x%x", "")
    s = string.gsub(s, "|r", "")
    s = string.gsub(s, "|T.-|t", "")
    s = string.gsub(s, "|H.-|h%[(.-)%]|h", "%1")
    s = string.gsub(s, "|H.-|h(.-)|h", "%1")
    s = string.gsub(s, "||", "|")
    local _, _, trimmed = string.find(s, "^%s*(.-)%s*$")
    return trimmed or ""
end

local CHAT_SUBTITLE_EVENTS = {
    CHAT_MSG_SAY = true,
    CHAT_MSG_YELL = true,
    CHAT_MSG_PARTY = true,
    CHAT_MSG_RAID = true,
    CHAT_MSG_RAID_LEADER = true,
    CHAT_MSG_WHISPER = true,
    CHAT_MSG_GUILD = true,
    CHAT_MSG_MONSTER_SAY = true,
    CHAT_MSG_MONSTER_YELL = true,
    CHAT_MSG_MONSTER_PARTY = true,
    CHAT_MSG_MONSTER_WHISPER = true,
    CHAT_MSG_MONSTER_EMOTE = true,
}

function UI:ShowSubtitleForLine(speakerName, speakerGuid, line)
    if self.db == nil or not self.db.subtitlesEnabled then
        return
    end
    if type(line) ~= "table" or type(line.text) ~= "string" or line.text == "" then
        return
    end
    local cleanText = stripWowMarkupForSubtitle(line.text)
    if cleanText == "" then
        return
    end
    local normGuid = self:NormalizeSpeakerKey(speakerGuid)
    local rawName = (type(speakerName) == "string" and speakerName) or ""
    local playerName = ""
    if type(UnitName) == "function" then
        local okN, n = pcall(UnitName, "player")
        if okN and type(n) == "string" and n ~= "" then
            playerName = n
        end
    end
    local baseName = string.gsub(rawName, " %(You%)$", "")
    local isSelfLine = (playerName ~= "" and baseName ~= "" and string.lower(baseName) == string.lower(playerName))
    if isSelfLine then
        rawName = playerName .. " (You)"
    end
    local hasRealName = (rawName ~= "")
    local textLower = string.lower(cleanText)
    local baseNameLower = string.lower(baseName)
    if self.subtitleEntries == nil then
        self.subtitleEntries = {}
    end
    local now = P.Now()
    local scopeKey = "npc"
    if type(line.scope) == "string" and line.scope ~= "" then
        scopeKey = string.lower(line.scope)
    end
    local col = SUBTITLE_SCOPE_COLORS[scopeKey] or SUBTITLE_SCOPE_COLORS.npc
    local textLen = string.len(cleanText)
    local duration = 3.0 + (textLen / 18.0)
    if duration > 12.0 then
        duration = 12.0
    end
    -- Check active rows first: merge/upgrade duplicates in place instead of stacking a second row.
    for i = 1, table.getn(self.subtitleEntries) do
        local existing = self.subtitleEntries[i]
        if type(existing) == "table" and existing.textLower == textLower then
            local sameGuid = (normGuid ~= "" and existing.guid ~= "" and existing.guid == normGuid)
            local sameBaseName = (baseNameLower ~= "" and existing.baseNameLower ~= "" and existing.baseNameLower == baseNameLower)
            local upgradeUnknown = (hasRealName and not existing.hasRealName and existing.guid ~= "") or
                                   (existing.hasRealName and not hasRealName and normGuid ~= "")
            if sameGuid or sameBaseName or upgradeUnknown then
                if hasRealName and not existing.hasRealName then
                    if existing.guid ~= "" then
                        self:RememberSpeakerName(existing.guid, rawName)
                    end
                    existing.label = rawName
                    existing.baseNameLower = baseNameLower
                    existing.muteKey = (isSelfLine and "") or baseName
                    existing.hasRealName = true
                end
                if existing.guid == "" and normGuid ~= "" then
                    existing.guid = normGuid
                    if existing.hasRealName and not existing.isSelf then
                        self:RememberSpeakerName(normGuid, existing.label)
                    end
                end
                existing.col = col
                existing.shownAt = now
                existing.expiresAt = now + duration
                self.lastSubtitleAt = now
                self.subtitleExpiresAt = now + duration
                self:RenderSubtitles()
                return
            end
        end
    end
    local label = rawName
    if not hasRealName then
        if normGuid ~= "" then
            label = "Speaker " .. string.sub(normGuid, -6)
        else
            label = "Voice"
        end
    end
    local dedupeKey = ((baseNameLower ~= "" and baseNameLower) or string.lower(label)) .. "|" .. textLower
    if self.lastSubtitleKey == dedupeKey and self.lastSubtitleAt > 0 and (now - self.lastSubtitleAt) < 2.5 then
        return
    end
    local muteKey = ""
    if hasRealName and not isSelfLine then
        muteKey = baseName
    elseif normGuid ~= "" and not isSelfLine then
        muteKey = normGuid
    end
    -- Replace previous row from the exact same speaker (by GUID, base name, or self).
    local speakerId = (isSelfLine and "self") or (normGuid ~= "" and normGuid) or ((baseNameLower ~= "" and baseNameLower) or string.lower(label))
    for i = table.getn(self.subtitleEntries), 1, -1 do
        local existing = self.subtitleEntries[i]
        if type(existing) == "table" then
            local matchSelf = (isSelfLine and existing.isSelf)
            local matchGuid = (normGuid ~= "" and existing.guid ~= "" and existing.guid == normGuid)
            local matchName = (baseNameLower ~= "" and existing.baseNameLower ~= "" and existing.baseNameLower == baseNameLower)
            if existing.speakerId == speakerId or matchSelf or matchGuid or matchName then
                table.remove(self.subtitleEntries, i)
            end
        end
    end
    table.insert(self.subtitleEntries, {
        guid = normGuid,
        speakerId = speakerId,
        baseNameLower = baseNameLower,
        isSelf = isSelfLine,
        label = label,
        text = cleanText,
        textLower = textLower,
        dedupeKey = dedupeKey,
        hasRealName = hasRealName,
        muteKey = muteKey,
        col = col,
        shownAt = now,
        expiresAt = now + duration,
    })
    local maxRows = self.MAX_SUBTITLE_LINES
    if self.db ~= nil and self.db.multiSubtitlesEnabled == false then
        maxRows = 1
    end
    while table.getn(self.subtitleEntries) > maxRows do
        table.remove(self.subtitleEntries, 1)
    end
    self.lastSubtitleKey = dedupeKey
    self.lastSubtitleAt = now
    self.currentSubtitleGuid = normGuid
    self.currentSubtitleTextLower = textLower
    self.currentSubtitleSpeaker = muteKey
    self.subtitleExpiresAt = now + duration
    self:RenderSubtitles()
end

function UI:OnChatSubtitleEvent(eventName, msg, sender)
    if self.db == nil or not self.db.subtitlesEnabled then
        return
    end
    if type(msg) ~= "string" or msg == "" then
        return
    end
    local senderName = ""
    if type(sender) == "string" then
        senderName = sender
    end
    local playerName = UnitName("player")
    local isSelf = (type(playerName) == "string" and playerName ~= "" and senderName ~= "" and
                    string.lower(senderName) == string.lower(playerName))
    local chScope = subtitleScopeFromEvent(eventName)
    if isSelf then
        if not self.db.selfSubtitlesEnabled then
            return
        end
        self:ShowSubtitleForLine(senderName .. " (You)", "", { text = msg, scope = chScope })
        return
    end
    if not self.db.chatSubtitlesEnabled then
        return
    end
    if senderName ~= "" and self:IsSpeakerMuted("", senderName) then
        return
    end
    self:ShowSubtitleForLine(senderName, "", { text = msg, scope = chScope })
end

function UI:TickSubtitle()
    if self.subtitleEntries == nil or table.getn(self.subtitleEntries) == 0 then
        return
    end
    local now = P.Now()
    local removed = false
    for i = table.getn(self.subtitleEntries), 1, -1 do
        local entry = self.subtitleEntries[i]
        if type(entry) ~= "table" or (entry.expiresAt or 0) <= now then
            table.remove(self.subtitleEntries, i)
            removed = true
        end
    end
    if removed then
        self:RenderSubtitles()
    end
end

function UI:SkipCurrentLine()
    local okCancel, resCancel = C.CallBridge2("CancelLine", "scope:all", "user_skip")
    local okStop, resStop = C.CallBridge1("StopSpeaking", "user_skip")
    local active = (okCancel and resCancel ~= false and resCancel ~= nil) or
                   (okStop and resStop ~= false and resStop ~= nil)
    self:HideSubtitle()
    if active then
        self:Chat("Skipped current voice line.")
    else
        self:Chat("Cleared subtitle (no active voice bridge playback).")
    end
end

function UI:OnVoiceModeAckReceived(ack)
    if type(ack) ~= "table" then
        return
    end
    local ackRevision = tonumber(ack.revision)
    local currentRevision = tonumber(self.voiceModeRevision) or 0
    if ackRevision ~= nil then
        if ackRevision < currentRevision then
            return
        end
        if ackRevision > currentRevision then
            self.voiceModeRevision = ackRevision
        end
    end
    local requested = ack.requested
    if not isValidVoiceMode(requested) then
        if self.db ~= nil and isValidVoiceMode(self.db.voiceMode) then
            requested = self.db.voiceMode
        else
            requested = "both"
        end
    end
    local effective = ack.effective
    if not isValidVoiceMode(effective) then
        effective = "players"
    end
    local hideEff = (ack.hideBotChat == true)
    local reason = "ok"
    if ack.reason ~= nil and tostring(ack.reason) ~= "" then
        reason = tostring(ack.reason)
    end
    self.lastVoiceModeAck = ack
    self.effectiveHideBotChat = hideEff
    self:ApplyEffectiveVoiceMode(effective, reason, false)
    self:DebugChat("VoiceMode ACK requested=" .. tostring(requested) .. " effective=" .. tostring(effective) .. " hideBotChat=" .. (hideEff and "1" or "0") .. " rev=" .. tostring(ackRevision) .. " reason=" .. reason)
    local reqHide = (self.db ~= nil and self.db.hideBotChat == true)
    local hideApplies = (effective == "both" or effective == "bots")
    local degraded = (effective ~= requested) or (hideApplies and hideEff ~= reqHide)
    if degraded then
        local noticeSig = tostring(requested) .. "|" .. tostring(effective) .. "|" .. (hideEff and "1" or "0") .. "|" .. reason
        if self.lastVoiceModeNotice ~= noticeSig then
            self.lastVoiceModeNotice = noticeSig
            self:Chat("Voice mode: requested " .. voiceModeLabel(requested) .. ", effective " .. voiceModeLabel(effective) .. " (" .. safeChatText(reason) .. "); hideBotChat=" .. (hideEff and "on" or "off") .. ".")
        end
    else
        self.lastVoiceModeNotice = nil
    end
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
end

function UI:OnSpatialReceived(spatial)
    if type(spatial) ~= "table" then
        return
    end
    C.CallBridge3("UpdateTalkerSpatial", spatial.routeId, spatial.dist, spatial.bearing)
end

function UI:OnSpatialDropReceived(routeId)
    if routeId == nil or routeId == "" then
        return
    end
    local normRoute = normalizeRouteId(routeId)
    if normRoute ~= nil and self.talkerMap ~= nil then
        self.talkerMap[normRoute] = nil
    end
    C.CallBridge1("RemoveTalker", routeId)
end

function UI:SetShowSpeakingIndicators(enabled)
    if self.db == nil then
        self:InitDB()
    end
    local nextVal = enabled and true or false
    self.db.showSpeakingIndicators = nextVal
    self:Chat("Target & party speaking indicators: " .. (nextVal and "ON" or "OFF") .. ".")
    self:TickSpeakingIndicators(0)
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
    return true
end

function UI:SetShowSelfSpeakingIndicator(enabled)
    if self.db == nil then
        self:InitDB()
    end
    local nextVal = enabled and true or false
    self.db.showSelfSpeakingIndicator = nextVal
    self:Chat("Self speaking indicator (PlayerFrame): " .. (nextVal and "ON" or "OFF") .. ".")
    self:TickSpeakingIndicators(0)
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
    return true
end

function UI:SetShowOverheadSpeakingIndicators(enabled)
    if self.db == nil then
        self:InitDB()
    end
    local nextVal = enabled and true or false
    self.db.showOverheadSpeakingIndicators = nextVal
    self:Chat("Overhead nameplate speaking indicators: " .. (nextVal and "ON" or "OFF") .. ".")
    if not nextVal then
        self:HideAllNameplateIndicators()
    else
        self:TickSpeakingIndicators(0)
    end
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
    return true
end

function UI:OnTalkerReceived(data)
    if type(data) ~= "table" or type(data.routeId) ~= "string" or data.routeId == "" then
        return
    end
    local map = self.talkerMap
    if map == nil then
        map = {}
        self.talkerMap = map
    end
    map[data.routeId] = {
        guid = data.guid,
        name = data.name,
        lastSeen = P.Now(),
    }
    self:RememberSpeakerName(data.guid, data.name)
    local count = 0
    for _ in pairs(map) do
        count = count + 1
    end
    while count > 128 do
        local oldestKey = nil
        local oldestAt = nil
        for k, entry in pairs(map) do
            local seen = (type(entry) == "table" and entry.lastSeen) or 0
            if oldestAt == nil or seen < oldestAt then
                oldestAt = seen
                oldestKey = k
            end
        end
        if oldestKey == nil then
            break
        end
        map[oldestKey] = nil
        count = count - 1
    end
end

function UI:OnSpeakingReceived(data)
    if type(data) ~= "table" or type(data.guid) ~= "string" or data.guid == "" then
        return
    end
    local map = self.speaking2dMap
    if map == nil then
        map = {}
        self.speaking2dMap = map
    end
    if data.active then
        local ttlSec = (tonumber(data.ttlMs) or 0) / 1000.0
        map[data.guid] = {
            name = data.name,
            expiresAt = P.Now() + ttlSec,
        }
        self:RememberSpeakerName(data.guid, data.name)
    else
        map[data.guid] = nil
    end
end

function UI:HideAllNameplateIndicators()
    if self.nameplateIcons == nil then
        return
    end
    for _, icon in pairs(self.nameplateIcons) do
        if icon ~= nil then
            icon._twvMatched = false
            icon:Hide()
        end
    end
end

function UI:GetPlateMetadata(plate)
    if plate == nil then
        return nil
    end
    if plate.nameplate ~= nil and plate.nameplate.name ~= nil then
        local cached = self.nameplateCache[plate]
        if cached == nil then
            cached = {
                isPlate = true,
                nameRegion = plate.nameplate.name,
                anchorFrame = plate.nameplate,
                isPfui = true,
            }
            self.nameplateCache[plate] = cached
        elseif not cached.isPfui then
            cached.isPlate = true
            cached.nameRegion = plate.nameplate.name
            cached.anchorFrame = plate.nameplate
            cached.isPfui = true
        end
        return cached
    end
    local cached = self.nameplateCache[plate]
    if cached ~= nil then
        return cached
    end
    if type(plate.GetName) == "function" then
        local okName, frameName = pcall(plate.GetName, plate)
        if okName and frameName ~= nil then
            cached = { isPlate = false }
            self.nameplateCache[plate] = cached
            return cached
        end
    end
    local state = self._plateInspectState
    state.hasStatusBar = false
    state.hasTexture = false
    state.nameRegion = nil
    if type(plate.GetChildren) == "function" then
        inspectPlateChildren8(state, plate:GetChildren())
    end
    if type(plate.GetRegions) == "function" then
        inspectPlateRegions16(state, plate:GetRegions())
    end
    local isPlate = (state.hasStatusBar or state.hasTexture)
    if not isPlate then
        cached = { isPlate = false }
        self.nameplateCache[plate] = cached
        return cached
    end
    if state.nameRegion ~= nil then
        cached = {
            isPlate = true,
            nameRegion = state.nameRegion,
            anchorFrame = plate,
            isPfui = false,
        }
        self.nameplateCache[plate] = cached
        return cached
    end
    return nil
end

function UI:UpdateNameplateIndicator(plate)
    if plate == nil or type(plate.IsShown) ~= "function" or not plate:IsShown() then
        return
    end
    local meta = self:GetPlateMetadata(plate)
    if meta == nil or not meta.isPlate or meta.nameRegion == nil then
        return
    end
    local nameText = nil
    if type(meta.nameRegion.GetText) == "function" then
        local okTxt, txt = pcall(meta.nameRegion.GetText, meta.nameRegion)
        if okTxt and type(txt) == "string" and txt ~= "" then
            nameText = txt
        end
    end
    if nameText == nil then
        return
    end
    local lvl = self.activeByName[string.lower(nameText)]
    if lvl == nil then
        return
    end
    local anchorFrame = meta.anchorFrame or plate
    local icon = self.nameplateIcons[plate]
    if icon == nil or icon:GetParent() ~= anchorFrame then
        icon = getOrCreateIndicator(anchorFrame, nil, 16, "BOTTOM", "TOP", 0, 4)
        self.nameplateIcons[plate] = icon
    end
    if icon ~= nil then
        icon._twvMatched = true
        setIndicatorVisible(icon, true, lvl)
    end
end

function UI:TickSpeakingIndicators(elapsed)
    if self.db == nil then
        return
    end
    local activeByGuid = self.activeByGuid
    local activeByName = self.activeByName
    for k in pairs(activeByGuid) do
        activeByGuid[k] = nil
    end
    for k in pairs(activeByName) do
        activeByName[k] = nil
    end

    local selfAudible, tts2dAudible, csv = C.GetActiveSpeakers()
    if not selfAudible and C.IsPttActive() and not HasBridgeMethod("GetActiveSpeakers") then
        selfAudible = true
    end

    local hasAnyRemoteSpeaker = false
    if type(csv) == "string" and csv ~= "" then
        for routeHex, lvlStr in string.gfind(csv, "([0-9a-fA-F]+):(%d+)") do
            local normRoute = normalizeRouteId(routeHex)
            local lvl = tonumber(lvlStr) or 50
            if normRoute ~= nil then
                local info = self.talkerMap[normRoute]
                if type(info) == "table" then
                    if info.guid ~= nil and info.guid ~= "" and info.guid ~= "0" then
                        local prev = activeByGuid[info.guid]
                        if prev == nil or lvl > prev then
                            activeByGuid[info.guid] = lvl
                        end
                        hasAnyRemoteSpeaker = true
                    end
                    if type(info.name) == "string" and info.name ~= "" then
                        local lowerName = string.lower(info.name)
                        local prevName = activeByName[lowerName]
                        if prevName == nil or lvl > prevName then
                            activeByName[lowerName] = lvl
                        end
                        hasAnyRemoteSpeaker = true
                    end
                end
            end
        end
    end

    local now = P.Now()
    local speaking2dMap = self.speaking2dMap
    for guid, entry in pairs(speaking2dMap) do
        if type(entry) ~= "table" or entry.expiresAt == nil or now >= entry.expiresAt then
            speaking2dMap[guid] = nil
        else
            local lvl2d = tts2dAudible and 85 or 75
            if guid ~= nil and guid ~= "" and guid ~= "0" then
                local prev = activeByGuid[guid]
                if prev == nil or lvl2d > prev then
                    activeByGuid[guid] = lvl2d
                end
                hasAnyRemoteSpeaker = true
            end
            if type(entry.name) == "string" and entry.name ~= "" then
                local lowerName = string.lower(entry.name)
                local prevName = activeByName[lowerName]
                if prevName == nil or lvl2d > prevName then
                    activeByName[lowerName] = lvl2d
                end
                hasAnyRemoteSpeaker = true
            end
        end
    end

    local showSelf = (self.db.showSelfSpeakingIndicator == true) and (selfAudible == true)
    updateUnitFrameIndicator(PlayerFrame, "PlayerFrame", showSelf, 90, 18, "TOPLEFT", "TOPLEFT", 18, -12)
    updateUnitFrameIndicator(pfPlayer, "pfPlayer", showSelf, 90, 18, "TOPRIGHT", "TOPRIGHT", -2, -2)
    updateUnitFrameIndicator(LUFUnitplayer, "LUFUnitplayer", showSelf, 90, 18, "TOPRIGHT", "TOPRIGHT", -2, -2)

    local showUnits = (self.db.showSpeakingIndicators == true)
    local targetActive, targetLvl = false, 0
    if showUnits then
        targetActive, targetLvl = matchUnit("target")
    end
    updateUnitFrameIndicator(TargetFrame, "TargetFrame", showUnits and targetActive, targetLvl, 18, "TOPRIGHT", "TOPRIGHT", -16, -10)
    updateUnitFrameIndicator(pfTarget, "pfTarget", showUnits and targetActive, targetLvl, 18, "TOPLEFT", "TOPLEFT", 2, -2)
    updateUnitFrameIndicator(LUFUnittarget, "LUFUnittarget", showUnits and targetActive, targetLvl, 18, "TOPLEFT", "TOPLEFT", 2, -2)

    for i = 1, 4 do
        local pActive, pLvl = false, 0
        if showUnits then
            pActive, pLvl = matchUnit(UI.PARTY_UNITS[i])
        end
        local showP = showUnits and pActive
        local blizzParty = nil
        local pfP = nil
        local lufP = nil
        if i == 1 then
            blizzParty, pfP, lufP = PartyMemberFrame1, pfParty1, LUFUnitparty1
        elseif i == 2 then
            blizzParty, pfP, lufP = PartyMemberFrame2, pfParty2, LUFUnitparty2
        elseif i == 3 then
            blizzParty, pfP, lufP = PartyMemberFrame3, pfParty3, LUFUnitparty3
        else
            blizzParty, pfP, lufP = PartyMemberFrame4, pfParty4, LUFUnitparty4
        end
        updateUnitFrameIndicator(blizzParty, UI.PARTY_FRAME_KEYS[i], showP, pLvl, 18, "TOPLEFT", "TOPLEFT", 6, -4)
        updateUnitFrameIndicator(pfP, UI.PF_PARTY_KEYS[i], showP, pLvl, 18, "TOPLEFT", "TOPLEFT", 2, -2)
        updateUnitFrameIndicator(lufP, UI.LUF_PARTY_KEYS[i], showP, pLvl, 18, "TOPLEFT", "TOPLEFT", 2, -2)
    end

    if self.db.showOverheadSpeakingIndicators == true and hasAnyRemoteSpeaker and WorldFrame ~= nil and type(WorldFrame.GetChildren) == "function" then
        for _, icon in pairs(self.nameplateIcons) do
            if icon ~= nil then
                icon._twvMatched = false
            end
        end
        scanWorldChildren64(self, WorldFrame:GetChildren())
        for _, icon in pairs(self.nameplateIcons) do
            if icon ~= nil and not icon._twvMatched then
                icon:Hide()
            end
        end
    else
        self:HideAllNameplateIndicators()
    end
end

function UI:OnCmdAckReceived(ack)
    if type(ack) ~= "table" then
        return
    end
    local status = ack.status or ""
    if status == "confirm" or status == "pending_confirm" then
        return
    end
    local intentText = safeChatText(ack.intent)
    local detailText = safeChatText(ack.detail or "")
    if status == "ok" then
        self:Chat("Command '" .. intentText .. "' acknowledged." .. (detailText ~= "" and (" " .. detailText) or ""))
    elseif status == "pending" then
        self:Chat("Command '" .. intentText .. "' pending." .. (detailText ~= "" and (" " .. detailText) or ""))
    else
        self:Chat("Command '" .. intentText .. "' " .. safeChatText(status) .. "." .. (detailText ~= "" and (" " .. detailText) or ""))
    end
    self:Refresh()
end

function UI:OnConfirmPrompt(prompt)
    if type(prompt) ~= "table" then
        return
    end
    self:Chat("Confirmation required for voice command '" .. safeChatText(prompt.intent) .. "'. Use the popup or /twv confirm | /twv decline.")
    self:InitStaticPopups()
    if type(StaticPopup_Show) == "function" and type(StaticPopupDialogs) == "table" and StaticPopupDialogs["TWOWVOICE_CMD_CONFIRM"] ~= nil then
        StaticPopup_Show("TWOWVOICE_CMD_CONFIRM")
    end
    self:Refresh()
end

function UI:OnPromptExpired(promptId, intent)
    self:Chat("Command confirmation expired for '" .. safeChatText(intent) .. "'.")
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
end

function UI:OnTicketCapReceived(cap)
    if type(cap) ~= "table" then
        return
    end
    self.warnedMissingRelayTicket = false
    self:DebugChat("TCAP received: relay=" .. tostring(cap.relayHost) .. ":" .. tostring(cap.relayPort) .. " ticket=" .. tostring(cap.ticketHost) .. ":" .. tostring(cap.ticketPort))
    local bridge = C.GetNativeBridge()
    if bridge ~= nil and type(bridge.SetMediaTicket) == "function" then
        local ok, applied = pcall(
            bridge.SetMediaTicket,
            cap.relayHost,
            cap.relayPort,
            cap.ticketHost,
            cap.ticketPort,
            cap.claimId,
            cap.claimToken
        )
        self:DebugChat("SetMediaTicket called ok=" .. tostring(ok) .. " applied=" .. tostring(applied))
    end
end

function UI:GetEffectiveSpatialDisplay()
    if self.db == nil then
        self:InitDB()
    end
    local srv = self.serverVoicePrefs
    local capMax = (srv ~= nil and tonumber(srv.capMaxRange)) or 100
    if not self.db.spatialCustom and srv ~= nil then
        return srv.defaultMinRange, srv.defaultMaxRange, srv.defaultBotsHearRadius, srv.defaultStereoPan, srv.defaultIncludeParty, capMax
    end
    local maxYd = tonumber(self.db.spatialMaxRange) or 40
    if maxYd > capMax then maxYd = capMax end
    if maxYd < 8 then maxYd = 8 end
    local minYd = tonumber(self.db.spatialMinRange) or 8
    if minYd > maxYd then minYd = maxYd end
    if minYd < 1 then minYd = 1 end
    local hearYd = tonumber(self.db.botsHearRadius) or 40
    if hearYd > capMax then hearYd = capMax end
    if hearYd < 1 then hearYd = 1 end
    local pan = self.db.spatialStereoPan and true or false
    if srv ~= nil and srv.defaultStereoPan == false then
        pan = false
    end
    local party = self.db.spatialIncludeParty and true or false
    return minYd, maxYd, hearYd, pan, party, capMax
end

function UI:ApplyLocalSpatialPrefs()
    local minYd, maxYd, _, pan = self:GetEffectiveSpatialDisplay()
    if type(C.SetSpatialRange) == "function" then
        C.SetSpatialRange(minYd, maxYd)
    end
    if type(C.SetSpatialAudioEnabled) == "function" then
        C.SetSpatialAudioEnabled(pan)
    end
end

function UI:ScheduleVoicePrefsSync(delay)
    local d = tonumber(delay)
    if d == nil or d < 0 then
        d = self.VOICE_PREFS_DEBOUNCE or 0.25
    end
    self.voicePrefsPendingSyncAt = P.Now() + d
end

function UI:FlushVoicePrefsSync()
    self.voicePrefsPendingSyncAt = nil
    if self.db == nil then
        self:InitDB()
    end
    if not P.state.capsReceived then
        return
    end
    if self.db.spatialCustom then
        P.SendVoicePrefs(
            self.db.spatialMinRange,
            self.db.spatialMaxRange,
            self.db.botsHearRadius,
            self.db.spatialStereoPan,
            self.db.spatialIncludeParty
        )
    else
        P.SendVoicePrefsReset()
    end
end

function UI:TickVoicePrefsPending()
    local pendingAt = self.voicePrefsPendingSyncAt
    if pendingAt == nil then
        return
    end
    if P.Now() < pendingAt then
        return
    end
    self:FlushVoicePrefsSync()
end

function UI:SetSpatialMinRange(value)
    if self.db == nil then self:InitDB() end
    local num = tonumber(value)
    if num == nil then return false end
    local _, curMax, curHear, curPan, curParty, capMax = self:GetEffectiveSpatialDisplay()
    num = math.floor(num + 0.5)
    if num < 1 then num = 1 elseif num > curMax then num = curMax end
    if not self.db.spatialCustom then
        self.db.spatialMaxRange = curMax
        self.db.botsHearRadius = curHear
        self.db.spatialStereoPan = curPan
        self.db.spatialIncludeParty = curParty
    end
    self.db.spatialCustom = true
    self.db.spatialMinRange = num
    self:ApplyLocalSpatialPrefs()
    self:ScheduleVoicePrefsSync(self.VOICE_PREFS_DEBOUNCE)
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
    return true
end

function UI:SetSpatialMaxRange(value)
    if self.db == nil then self:InitDB() end
    local num = tonumber(value)
    if num == nil then return false end
    local curMin, _, curHear, curPan, curParty, capMax = self:GetEffectiveSpatialDisplay()
    num = math.floor(num + 0.5)
    if num < 8 then num = 8 elseif num > capMax then num = capMax end
    if not self.db.spatialCustom then
        self.db.spatialMinRange = curMin
        self.db.botsHearRadius = curHear
        self.db.spatialStereoPan = curPan
        self.db.spatialIncludeParty = curParty
    end
    self.db.spatialCustom = true
    self.db.spatialMaxRange = num
    if self.db.spatialMinRange > num then
        self.db.spatialMinRange = num
    end
    self:ApplyLocalSpatialPrefs()
    self:ScheduleVoicePrefsSync(self.VOICE_PREFS_DEBOUNCE)
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
    return true
end

function UI:SetBotsHearRadius(value)
    if self.db == nil then self:InitDB() end
    local num = tonumber(value)
    if num == nil then return false end
    local curMin, curMax, _, curPan, curParty, capMax = self:GetEffectiveSpatialDisplay()
    num = math.floor(num + 0.5)
    if num < 1 then num = 1 elseif num > capMax then num = capMax end
    if not self.db.spatialCustom then
        self.db.spatialMinRange = curMin
        self.db.spatialMaxRange = curMax
        self.db.spatialStereoPan = curPan
        self.db.spatialIncludeParty = curParty
    end
    self.db.spatialCustom = true
    self.db.botsHearRadius = num
    self:ScheduleVoicePrefsSync(self.VOICE_PREFS_DEBOUNCE)
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
    return true
end

function UI:SetSpatialStereoPan(enabled)
    if self.db == nil then self:InitDB() end
    local curMin, curMax, curHear, _, curParty = self:GetEffectiveSpatialDisplay()
    if not self.db.spatialCustom then
        self.db.spatialMinRange = curMin
        self.db.spatialMaxRange = curMax
        self.db.botsHearRadius = curHear
        self.db.spatialIncludeParty = curParty
    end
    self.db.spatialCustom = true
    self.db.spatialStereoPan = enabled and true or false
    self:ApplyLocalSpatialPrefs()
    self:ScheduleVoicePrefsSync(self.VOICE_PREFS_DEBOUNCE)
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
    return true
end

function UI:SetSpatialIncludeParty(enabled)
    if self.db == nil then self:InitDB() end
    local curMin, curMax, curHear, curPan = self:GetEffectiveSpatialDisplay()
    if not self.db.spatialCustom then
        self.db.spatialMinRange = curMin
        self.db.spatialMaxRange = curMax
        self.db.botsHearRadius = curHear
        self.db.spatialStereoPan = curPan
    end
    self.db.spatialCustom = true
    self.db.spatialIncludeParty = enabled and true or false
    self:ScheduleVoicePrefsSync(self.VOICE_PREFS_DEBOUNCE)
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
    return true
end

function UI:ResetSpatialPrefsToServer()
    if self.db == nil then self:InitDB() end
    self.db.spatialCustom = false
    self.voicePrefsPendingSyncAt = nil
    if self.serverVoicePrefs ~= nil then
        self.db.spatialMinRange = self.serverVoicePrefs.defaultMinRange
        self.db.spatialMaxRange = self.serverVoicePrefs.defaultMaxRange
        self.db.botsHearRadius = self.serverVoicePrefs.defaultBotsHearRadius
        self.db.spatialStereoPan = self.serverVoicePrefs.defaultStereoPan
        self.db.spatialIncludeParty = self.serverVoicePrefs.defaultIncludeParty
    else
        local def = defaultDB()
        self.db.spatialMinRange = def.spatialMinRange
        self.db.spatialMaxRange = def.spatialMaxRange
        self.db.botsHearRadius = def.botsHearRadius
        self.db.spatialStereoPan = def.spatialStereoPan
        self.db.spatialIncludeParty = def.spatialIncludeParty
    end
    self:ApplyLocalSpatialPrefs()
    if P.state.capsReceived then
        P.SendVoicePrefsReset()
    end
    self:Chat("Proximity settings reset to server .conf defaults.")
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
end

function UI:OnSttLangAckReceived(ack)
    if type(ack) ~= "table" then
        return
    end
    self.serverSttLang = ack
    if self.db == nil then
        self:InitDB()
    end
    if not self.sttLangSentOnLogin then
        self.sttLangSentOnLogin = true
        if self.db.sttLangMode ~= "primary" then
            P.SendSttLang(self.db.sttLangMode)
        end
    end
    self:Refresh()
end

function UI:SetSttLangMode(mode)
    if self.db == nil then
        self:InitDB()
    end
    local nextMode = string.lower(tostring(mode or ""))
    if nextMode == "dual" then
        nextMode = "pair"
    end
    if not isValidSttLangMode(nextMode) then
        self:Chat("Invalid STT language mode. Use primary, pair (dual), or auto.")
        return false
    end
    local srv = self.serverSttLang
    if srv ~= nil then
        if srv.allowAuto == false and nextMode ~= "primary" then
            self:Chat("Server policy restricts STT language to Primary only.")
            self:Refresh()
            return false
        end
        if nextMode == "pair" and (srv.secondary == "" or srv.secondary == srv.primary) then
            self:Chat("Dual STT language mode is unavailable (no secondary language configured on server).")
            self:Refresh()
            return false
        end
    end
    self.db.sttLangMode = nextMode
    if P.state.capsReceived then
        local ok, reason = P.SendSttLang(nextMode)
        if ok then
            self:Chat("STT language mode set to: " .. sttLangModeLabel(nextMode) .. ".")
        else
            self:Chat("STT language mode saved locally (" .. sttLangModeLabel(nextMode) .. "), send failed: " .. tostring(reason) .. ".")
        end
    else
        self:Chat("STT language mode saved: " .. sttLangModeLabel(nextMode) .. " (awaiting server CAPS).")
    end
    self:Refresh()
    return true
end

function UI:OnPartyVoiceAckReceived(ack)
    if type(ack) ~= "table" then
        return
    end
    self.serverPartyVoice = ack
    if self.db == nil then
        self:InitDB()
    end
    if not self.partyVoiceSentOnLogin then
        self.partyVoiceSentOnLogin = true
        if self.db.partyVoiceEnabled == false then
            P.SendPartyVoice(false)
        end
    end
    self:Refresh()
end

function UI:SetPartyVoiceEnabled(enabled)
    if self.db == nil then
        self:InitDB()
    end
    local nextVal = enabled and true or false
    if nextVal and self.serverPartyVoice ~= nil and self.serverPartyVoice.defaultEnabled == false then
        self:Chat("Party chat voice (bots/NPCs) is disabled by server default.")
        self:Refresh()
        return false
    end
    self.db.partyVoiceEnabled = nextVal
    if P.state.capsReceived then
        local ok, reason = P.SendPartyVoice(nextVal)
        if ok then
            self:Chat("Party chat voice (bots/NPCs): " .. (nextVal and "ON" or "OFF") .. ".")
        else
            self:Chat("Party chat voice saved locally (" .. (nextVal and "ON" or "OFF") .. "), send failed: " .. tostring(reason) .. ".")
        end
    else
        self:Chat("Party chat voice (bots/NPCs) saved: " .. (nextVal and "ON" or "OFF") .. " (awaiting server CAPS).")
    end
    self:Refresh()
    return true
end

function UI:OnSelfVoiceAckReceived(ack)
    if type(ack) ~= "table" then
        return
    end
    self.serverSelfVoice = ack
    if self.db == nil then
        self:InitDB()
    end
    if not self.selfVoiceSentOnLogin then
        self.selfVoiceSentOnLogin = true
        if self.db.selfVoiceEnabled == false then
            P.SendSelfVoice(false)
        end
    end
    self:Refresh()
end

function UI:SetSelfVoiceEnabled(enabled)
    if self.db == nil then
        self:InitDB()
    end
    local nextVal = enabled and true or false
    if nextVal and self.serverSelfVoice ~= nil and self.serverSelfVoice.defaultEnabled == false then
        self:Chat("Hear my own chat voice is disabled by server default.")
        self:Refresh()
        return false
    end
    self.db.selfVoiceEnabled = nextVal
    if P.state.capsReceived then
        local ok, reason = P.SendSelfVoice(nextVal)
        if ok then
            self:Chat("Hear my own chat voice: " .. (nextVal and "ON" or "OFF") .. ".")
        else
            self:Chat("Self voice saved locally (" .. (nextVal and "ON" or "OFF") .. "), send failed: " .. tostring(reason) .. ".")
        end
    else
        self:Chat("Hear my own chat voice saved: " .. (nextVal and "ON" or "OFF") .. " (awaiting server CAPS).")
    end
    self:Refresh()
    return true
end

function UI:OnVoiceProfileAckReceived(ack)
    if type(ack) ~= "table" then
        return
    end
    self.serverVoiceProfile = ack.effective or "auto"
    if self.db == nil then
        self:InitDB()
    end
    if not self.voiceProfileSentOnLogin then
        self.voiceProfileSentOnLogin = true
        local saved = string.lower(tostring(self.db.voiceProfile or "auto"))
        if saved ~= "auto" and isSafeProfileKey(saved) and ack.effective == "auto" then
            P.SendVoiceProfile(saved)
        end
    end
    self:Refresh()
end

function UI:OnProxHumanAckReceived(ack)
    if type(ack) ~= "table" then
        return
    end
    self.serverProxHuman = ack
    if self.db == nil then
        self:InitDB()
    end
    if not self.proxHumanSentOnLogin and P.IsHumanVoiceProximitySupported() then
        self.proxHumanSentOnLogin = true
        if self.db.proxHumanVoicesCustom and not ack.forcedGlobal and self.db.proxHumanVoices ~= ack.effective then
            P.SendProxHuman(self.db.proxHumanVoices)
        end
    end
    self:Refresh()
end

function UI:SetProxHumanVoices(enabled)
    if self.db == nil then
        self:InitDB()
    end
    if not P.IsHumanVoiceProximitySupported() then
        self:Chat("Human voices only (proximity / PTT) is not supported by this server (missing policy bit 0x8000).")
        self:Refresh()
        return false
    end
    if self.serverProxHuman ~= nil and self.serverProxHuman.forcedGlobal then
        self:Chat("Human voices only is forced globally ON by server policy (ForceHumanVoices=1).")
        self:Refresh()
        return false
    end
    local nextVal = enabled and true or false
    self.db.proxHumanVoices = nextVal
    self.db.proxHumanVoicesCustom = true
    if P.state.capsReceived then
        local ok, reason = P.SendProxHuman(nextVal)
        if ok then
            self:Chat("Human voices only (proximity / PTT replies): " .. (nextVal and "ON" or "OFF") .. ".")
        else
            self:Chat("Human voices only saved locally (" .. (nextVal and "ON" or "OFF") .. "), send failed: " .. tostring(reason) .. ".")
        end
    else
        self:Chat("Human voices only (proximity / PTT replies) saved: " .. (nextVal and "ON" or "OFF") .. " (awaiting server CAPS).")
    end
    self:Refresh()
    return true
end

function UI:OnVoicePrefsAckReceived(ack)
    if type(ack) ~= "table" then
        return
    end
    self.serverVoicePrefs = ack
    if self.db == nil then
        self:InitDB()
    end
    if not self.db.spatialCustom then
        self.db.spatialMinRange = ack.defaultMinRange
        self.db.spatialMaxRange = ack.defaultMaxRange
        self.db.botsHearRadius = ack.defaultBotsHearRadius
        self.db.spatialStereoPan = ack.defaultStereoPan
        self.db.spatialIncludeParty = ack.defaultIncludeParty
        self:ApplyLocalSpatialPrefs()
    elseif not self.voicePrefsSentOnLogin then
        self.voicePrefsSentOnLogin = true
        self:FlushVoicePrefsSync()
    else
        -- Apply server-clamped effective range & pan back to local AudioHost.
        if type(C.SetSpatialRange) == "function" then
            C.SetSpatialRange(ack.minRange, ack.maxRange)
        end
        if type(C.SetSpatialAudioEnabled) == "function" then
            C.SetSpatialAudioEnabled(ack.stereoPan)
        end
    end
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
end

function UI:OnStateChange(kind, data)
    if kind == "protocol_mismatch" then
        self.voiceModePendingSyncAt = nil
        self.voiceModeRevision = (tonumber(self.voiceModeRevision) or 0) + 1
        self.effectiveHideBotChat = false
        self:ApplyEffectiveVoiceMode("players", "protocol_mismatch", false)
    end
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
end

function UI:OnAddonMessage(prefix, message, channel, sender)
    if prefix ~= P.PREFIX then
        return
    end
    local ok, outcome = P.HandleAddonMessage(prefix, message, channel, sender)
    self:DebugChat("AddonMessage ch=" .. tostring(channel) .. " from=" .. tostring(sender) .. " ok=" .. tostring(ok) .. " outcome=" .. tostring(outcome))
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh()
    end
end

function UI:PollBridge()
    local status = getBridgeStatusSafe()
    if status ~= nil then
        C.UpdateFromBridge(status)
    end
    if self.helloPendingRetryAt ~= nil and not P.state.capsReceived and P.Now() >= self.helloPendingRetryAt then
        self.helloPendingRetryAt = nil
        self:DebugChat("CAPS still pending after world entry; retrying handshake HELLO.")
        self:SendHello()
    end
    local ok, stt = C.CallBridge0("PollStt")
    if ok and type(stt) == "table" and stt.valid then
        self:DispatchSttResult(stt, status)
    end
    if self.panel ~= nil and self.panel:IsShown() then
        self:Refresh(status)
    end
end

function UI:OnAddonLoaded()
    self:InitDB()
    self:InitStaticPopups()
    -- Send pipe-free .vtwv frames (`|` -> `~`) over SAY so core ChatStrictLinkChecking
    -- never rejects control handshakes before VoiceIntegrationModule intercepts `.vtwv`.
    P.SetTransport(function(frame)
        if type(SendChatMessage) ~= "function" then
            return false, "no_chat_api"
        end
        if not P.ValidateOutboundFrame(frame) then
            return false, "bad_frame"
        end
        local safeWire = string.gsub(frame, "|", "~")
        local line = ".vtwv " .. safeWire
        if string.len(line) > 255 then
            return false, "too_long_for_say"
        end
        SendChatMessage(line, "SAY")
        UI:DebugChat("TX chat control: " .. line)
        return true, "sent"
    end)
    P.SetCallbacks({
        onCaps = function(snapshot)
            UI:OnCapsReceived(snapshot)
        end,
        onLine = function(line)
            UI:OnLineReceived(line)
        end,
        onCancel = function(target, reason)
            UI:OnCancelReceived(target, reason)
        end,
        onCmdAck = function(ack)
            UI:OnCmdAckReceived(ack)
        end,
        onConfirmPrompt = function(prompt)
            UI:OnConfirmPrompt(prompt)
        end,
        onPromptExpired = function(promptId, intent)
            UI:OnPromptExpired(promptId, intent)
        end,
        onStateChange = function(kind, data)
            UI:OnStateChange(kind, data)
        end,
        onTicketCap = function(cap)
            UI:OnTicketCapReceived(cap)
        end,
        onSttResult = function(stt)
            UI:DispatchSttResult(stt)
        end,
        onVoiceModeAck = function(ack)
            UI:OnVoiceModeAckReceived(ack)
        end,
        onVoicePrefsAck = function(ack)
            UI:OnVoicePrefsAckReceived(ack)
        end,
        onSttLangAck = function(ack)
            UI:OnSttLangAckReceived(ack)
        end,
        onPartyVoiceAck = function(ack)
            UI:OnPartyVoiceAckReceived(ack)
        end,
        onSelfVoiceAck = function(ack)
            UI:OnSelfVoiceAckReceived(ack)
        end,
        onProxHumanAck = function(ack)
            UI:OnProxHumanAckReceived(ack)
        end,
        onVoiceProfileAck = function(ack)
            UI:OnVoiceProfileAckReceived(ack)
        end,
        onSpatial = function(spatial)
            UI:OnSpatialReceived(spatial)
        end,
        onSpatialDrop = function(routeId)
            UI:OnSpatialDropReceived(routeId)
        end,
        onTalker = function(data)
            UI:OnTalkerReceived(data)
        end,
        onSpeaking = function(data)
            UI:OnSpeakingReceived(data)
        end,
    })
end

function UI:OnPlayerLogin()
    if self.db == nil then
        self:InitDB()
    end
    C.CallBridge1("SetMuted", self.db.muted)
    C.CallBridge1("SetMuteWhenMinimized", self.db.muteWhenMinimized)
    C.CallBridge1("SetFullDuplex", self.db.fullDuplex)
    C.CallBridge1("SetVolume", self.db.volume)
    C.CallBridge1("SetDebug", self.db.debug)
    self.voicePrefsSentOnLogin = false
    self.sttLangSentOnLogin = false
    self.partyVoiceSentOnLogin = false
    self.selfVoiceSentOnLogin = false
    self.proxHumanSentOnLogin = false
    self.serverProxHuman = nil
    self:ApplyLocalSpatialPrefs()
    self:InitStaticPopups()
    self:BuildMinimapButton()
    self:BuildPanel()
    if self.db.subtitlesEnabled and not self.db.subtitlesLocked then
        self:RenderSubtitles()
    end
    self:ApplyEffectiveVoiceMode("players", "awaiting_caps", false)
    self:ScheduleVoiceModeSync(self.VOICE_MODE_CAPS_DELAY, true)
    self:Refresh()
    if not self.sessionStarted then
        self.sessionStarted = true
        local eff = self:GetFallbackState()
        if eff.isFallback then
            self:Chat("Ready. Text fallback active: " .. table.concat(eff.reasons, "; ") .. ". Panel: /twv or minimap button")
        else
            self:Chat("Ready. Panel: /twv or minimap button")
        end
    end
end

local eventFrame = CreateFrame("Frame", "TwowVoiceEventFrame")
TwowVoiceEventFrame = eventFrame

eventFrame:SetScript("OnEvent", function()
    local currentEvent = event
    local a1 = arg1
    local a2 = arg2
    local a3 = arg3
    local a4 = arg4
    if currentEvent == "ADDON_LOADED" then
        if a1 == UI.ADDON_NAME then
            UI:OnAddonLoaded()
        end
    elseif currentEvent == "PLAYER_LOGIN" then
        UI:OnPlayerLogin()
    elseif currentEvent == "PLAYER_ENTERING_WORLD" then
        if not P.state.capsReceived then
            UI:SendHello()
            UI.helloPendingRetryAt = P.Now() + 2.5
        end
    elseif currentEvent == "PLAYER_LOGOUT" then
        UI:SaveWindowPosition()
    elseif currentEvent == "CHAT_MSG_ADDON" then
        UI:OnAddonMessage(a1, a2, a3, a4)
    elseif currentEvent == "PLAYER_TARGET_CHANGED" then
        if UI.panel ~= nil and UI.panel:IsShown() then
            UI:Refresh()
        end
    elseif CHAT_SUBTITLE_EVENTS[currentEvent] then
        UI:OnChatSubtitleEvent(currentEvent, a1, a2)
    elseif C.IsNarrationEvent(currentEvent) then
        C.OnNarrationEvent(currentEvent)
        if UI.panel ~= nil and UI.panel:IsShown() then
            UI:Refresh()
        end
    end
end)

local REGISTERED_EVENTS = {
    "ADDON_LOADED",
    "PLAYER_LOGIN",
    "PLAYER_ENTERING_WORLD",
    "PLAYER_LOGOUT",
    "CHAT_MSG_ADDON",
    "PLAYER_TARGET_CHANGED",
    "QUEST_DETAIL",
    "QUEST_PROGRESS",
    "QUEST_COMPLETE",
    "QUEST_GREETING",
    "QUEST_FINISHED",
    "GOSSIP_SHOW",
    "GOSSIP_CLOSED",
    "QUEST_ACCEPTED",
    "QUEST_TURNED_IN",
    "CHAT_MSG_SAY",
    "CHAT_MSG_YELL",
    "CHAT_MSG_PARTY",
    "CHAT_MSG_RAID",
    "CHAT_MSG_RAID_LEADER",
    "CHAT_MSG_WHISPER",
    "CHAT_MSG_GUILD",
    "CHAT_MSG_MONSTER_SAY",
    "CHAT_MSG_MONSTER_YELL",
    "CHAT_MSG_MONSTER_PARTY",
    "CHAT_MSG_MONSTER_WHISPER",
    "CHAT_MSG_MONSTER_EMOTE",
}

for i = 1, table.getn(REGISTERED_EVENTS) do
    eventFrame:RegisterEvent(REGISTERED_EVENTS[i])
end

eventFrame:SetScript("OnUpdate", function()
    local elapsed = arg1 or 0
    UI.updateElapsed = (UI.updateElapsed or 0) + elapsed
    UI.speakerUpdateElapsed = (UI.speakerUpdateElapsed or 0) + elapsed
    if UI.voiceModePendingSyncAt ~= nil then
        UI:TickVoiceModePending()
    end
    if UI.voicePrefsPendingSyncAt ~= nil then
        UI:TickVoicePrefsPending()
    end
    UI:TickSubtitle()
    if UI.speakerUpdateElapsed >= 0.12 then
        local spkElapsed = UI.speakerUpdateElapsed
        UI.speakerUpdateElapsed = 0
        UI:TickSpeakingIndicators(spkElapsed)
    end
    if UI.updateElapsed < 0.25 then
        return
    end
    UI.updateElapsed = 0
    C.Tick()
    P.Tick()
    UI:PollBridge()
end)

SLASH_TWOWVOICE1 = "/twv"
SLASH_TWOWVOICE2 = "/twowvoice"
SlashCmdList["TWOWVOICE"] = function(msg)
    TwowVoiceUI:HandleSlash(msg)
end
