// mod-twow-proximity-voice — server-authoritative proximity voice control module.
// Phase 02 Worker 01 — Turtle WoW Integrated Voice System (C++14-clean)

#include "ProximityVoiceModule.h"
#include "TwowVoice/ServerAudioBus.hpp"

#include "Chat.h"
#include "Config/Config.h"
#include "Database/DatabaseEnv.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectGuid.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptObjects.h"
#include "SharedDefines.h"
#include "SocialMgr.h"
#include "World.h"
#include "WorldSession.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <limits>
#include <memory>
#include <set>
#include <sstream>
#include <utility>

namespace twow_voice {

namespace {

std::string TrimCopy(const std::string& value) {
    std::size_t begin = 0;
    while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) {
        ++begin;
    }
    std::size_t end = value.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) {
        --end;
    }
    return value.substr(begin, end - begin);
}

std::string LowerCopy(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    for (std::size_t i = 0; i < value.size(); ++i) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(value[i]))));
    }
    return out;
}

std::vector<std::string> SplitWhitespace(const std::string& input) {
    std::vector<std::string> tokens;
    std::istringstream iss(input);
    std::string token;
    while (iss >> token) {
        tokens.push_back(token);
    }
    return tokens;
}

std::string JoinFrom(const std::vector<std::string>& tokens, std::size_t start) {
    std::ostringstream oss;
    for (std::size_t i = start; i < tokens.size(); ++i) {
        if (i != start) {
            oss << ' ';
        }
        oss << tokens[i];
    }
    return oss.str();
}

std::string SanitizeReason(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    for (std::size_t i = 0; i < input.size() && out.size() < 200; ++i) {
        const unsigned char ch = static_cast<unsigned char>(input[i]);
        if (ch < 0x20 || ch == 0x7F) {
            out.push_back(' ');
        } else {
            out.push_back(static_cast<char>(ch));
        }
    }
    return TrimCopy(out);
}

// Escape a sanitized string for a single-quoted MariaDB literal without
// touching the non-thread-safe Database::escape_string helper.
std::string EscapeSqlLiteral(const std::string& input) {
    std::string out;
    out.reserve(input.size() * 2);
    for (std::size_t i = 0; i < input.size(); ++i) {
        const char ch = input[i];
        if (ch == '\\') {
            out += "\\\\";
        } else if (ch == '\'') {
            out += "''";
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

bool ParseUint64Decimal(const std::string& text, std::uint64_t& out) {
    if (text.empty()) {
        return false;
    }
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        if (ch < '0' || ch > '9') {
            return false;
        }
        const std::uint64_t digit = static_cast<std::uint64_t>(ch - '0');
        if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10ULL) {
            return false;
        }
        value = value * 10ULL + digit;
    }
    out = value;
    return true;
}

bool ParseHexUint64(const std::string& text, std::uint64_t& out) {
    if (text.size() < 3 || text[0] != '0' || (text[1] != 'x' && text[1] != 'X')) {
        return false;
    }
    std::uint64_t value = 0;
    for (std::size_t i = 2; i < text.size(); ++i) {
        const char ch = text[i];
        std::uint64_t digit = 0;
        if (ch >= '0' && ch <= '9') {
            digit = static_cast<std::uint64_t>(ch - '0');
        } else if (ch >= 'a' && ch <= 'f') {
            digit = static_cast<std::uint64_t>(ch - 'a' + 10);
        } else if (ch >= 'A' && ch <= 'F') {
            digit = static_cast<std::uint64_t>(ch - 'A' + 10);
        } else {
            return false;
        }
        if (value > (std::numeric_limits<std::uint64_t>::max() >> 4)) {
            return false;
        }
        value = (value << 4) | digit;
    }
    out = value;
    return true;
}

std::uint32_t ClampU32(int32 value, std::uint32_t minValue, std::uint32_t maxValue) {
    if (value < static_cast<int32>(minValue)) {
        return minValue;
    }
    if (value > static_cast<int32>(maxValue)) {
        return maxValue;
    }
    return static_cast<std::uint32_t>(value);
}

bool IsConnectedHumanPlayer(Player* player) {
    if (!player) {
        return false;
    }
    WorldSession* session = player->GetSession();
    if (!session) {
        return false;
    }
    if (!session->IsConnected() || !session->HasNetworkTransport() || session->IsHeadless()) {
        return false;
    }
    return player->IsInWorld();
}

bool ResolveTargetGuid(const std::string& token, ObjectGuid& outGuid, std::string& outName) {
    if (token.empty()) {
        return false;
    }
    if (token.size() >= 3 && token[0] == '0' && (token[1] == 'x' || token[1] == 'X')) {
        std::uint64_t raw = 0;
        if (!ParseHexUint64(token, raw) || raw == 0) {
            return false;
        }
        outGuid = ObjectGuid(raw);
        outName = token;
        return true;
    }
    if (Player* online = ObjectAccessor::FindPlayerByName(token.c_str())) {
        outGuid = online->GetObjectGuid();
        outName = online->GetName();
        return true;
    }
    const ObjectGuid guid = sObjectMgr.GetPlayerGuidByName(token);
    if (!guid.IsEmpty()) {
        outGuid = guid;
        outName = token;
        return true;
    }
    if (CharacterDatabase) {
        const std::string escaped = EscapeSqlLiteral(token);
        std::unique_ptr<QueryResult> result = CharacterDatabase.PQuery(
            "SELECT `guid` FROM `characters` WHERE `name` = '%s' LIMIT 1", escaped.c_str());
        if (result && result->GetRowCount() > 0) {
            Field* fields = result->Fetch();
            if (fields) {
                const std::uint32_t guidLow = fields[0].GetUInt32();
                if (guidLow != 0) {
                    outGuid = ObjectGuid(HIGHGUID_PLAYER, guidLow);
                    outName = token;
                    return true;
                }
            }
        }
    }
    return false;
}

std::uint32_t ResolveAccountId(const ObjectGuid& guid, std::string& outName) {
    if (guid.IsEmpty()) {
        return 0;
    }
    if (Player* online = ObjectAccessor::FindPlayer(guid)) {
        outName = online->GetName();
        return online->GetSession() ? online->GetSession()->GetAccountId() : 0;
    }
    if (!CharacterDatabase) {
        return 0;
    }
    std::unique_ptr<QueryResult> result = CharacterDatabase.PQuery(
        "SELECT `account`, `name` FROM `characters` WHERE `guid` = %u", guid.GetCounter());
    if (!result || result->GetRowCount() == 0) {
        return 0;
    }
    Field* fields = result->Fetch();
    if (!fields) {
        return 0;
    }
    outName = fields[1].GetCppString();
    return fields[0].GetUInt32();
}

AudienceRelation BuildRelation(Player* listener, Player* speaker,
                               const PlayerVoiceView& listenerView,
                               const PlayerVoiceView& speakerView) {
    AudienceRelation rel;
    rel.sameFaction = (listenerView.teamId == speakerView.teamId);
    rel.sameParty = listener->IsInSameGroupWith(speaker);
    rel.sameRaid = listener->IsInSameRaidWith(speaker);
    rel.sameGuild = (listenerView.guildId != 0 && listenerView.guildId == speakerView.guildId);
    rel.listenerCanSeeSpeaker = listener->CanSeeInWorld(speaker);
    rel.speakerCanSeeListener = speaker->CanSeeInWorld(listener);
    if (PlayerSocial* listenerSocial = listener->FindSocial()) {
        rel.listenerHasFriend = listenerSocial->HasFriend(speaker->GetObjectGuid());
        rel.listenerIgnoresSpeaker = listenerSocial->HasIgnore(speaker->GetObjectGuid());
    }
    if (PlayerSocial* speakerSocial = speaker->FindSocial()) {
        rel.speakerHasFriend = speakerSocial->HasFriend(listener->GetObjectGuid());
        rel.speakerIgnoresListener = speakerSocial->HasIgnore(listener->GetObjectGuid());
    }
    return rel;
}

constexpr double kSpatialPi = 3.14159265358979323846;
constexpr double kSpatialTwoPi = 6.28318530717958647692;
constexpr double kSpatialMoveYardsThreshold = 1.0;
constexpr double kSpatialRotateRadThreshold = 0.15;
constexpr std::uint64_t kSpatialKeepaliveMs = 1500ULL;
constexpr std::size_t kMaxSpatialFramesPerRefresh = 256u;

double WrapSpatialAnglePi(double angle) {
    while (angle > kSpatialPi) {
        angle -= kSpatialTwoPi;
    }
    while (angle < -kSpatialPi) {
        angle += kSpatialTwoPi;
    }
    return angle;
}

// Compact server -> addon spatial frame (<= 255 B SendAddonMessage):
//   V1|SPATIAL|<routeIdHex16>|<distYards fixed1>|<bearingRad fixed2>
// routeIdHex16 is bare lowercase 16-char hex matching TicketExchangeServer.
std::string FormatSpatialFrame(std::uint64_t routeId, double distYd, double bearingRad) {
    char tail[64];
    std::snprintf(tail, sizeof(tail), "%.1f|%.2f", distYd, bearingRad);
    return "V1|SPATIAL|" + ticket_exchange_detail::HexU64(routeId) + "|" + std::string(tail);
}

std::string FormatSpatialDropFrame(std::uint64_t routeId) {
    return "V1|SPATIAL_DROP|" + ticket_exchange_detail::HexU64(routeId);
}

constexpr std::size_t kMaxTalkerNameBytes = 48u;

std::string SanitizeTalkerName(const std::string& input) {
    std::string cleaned;
    cleaned.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(input[i]);
        // Allow ASCII printable characters only (0x20..0x7E), stripping
        // addon delimiters ('|', '~') and control/non-ASCII bytes.
        if (ch < 0x20 || ch >= 0x7F || ch == '|' || ch == '~') {
            continue;
        }
        cleaned.push_back(static_cast<char>(ch));
    }
    std::string trimmed = TrimCopy(cleaned);
    if (trimmed.size() > kMaxTalkerNameBytes) {
        trimmed.resize(kMaxTalkerNameBytes);
        trimmed = TrimCopy(trimmed);
    }
    return trimmed;
}

// Compact server -> addon talker metadata frame (<= 255 B SendAddonMessage):
//   V1|TALKER|<routeIdHex16>|0x<guidHex16>|<safeName>
std::string FormatTalkerFrame(std::uint64_t routeId,
                              std::uint64_t speakerGuid,
                              const std::string& rawName) {
    if (routeId == 0 || speakerGuid == 0) {
        return std::string();
    }
    const std::string safeName = SanitizeTalkerName(rawName);
    if (safeName.empty()) {
        return std::string();
    }
    return "V1|TALKER|" + ticket_exchange_detail::HexU64(routeId) +
           "|0x" + ticket_exchange_detail::HexU64(speakerGuid) + "|" + safeName;
}

struct DesiredSpatial {
    float distYd = 0.0f;
    float bearingRad = 0.0f;
    std::size_t speakerIndex = 0;
};

} // namespace

// ---------------------------------------------------------------------------
// Script registrations
// ---------------------------------------------------------------------------

namespace {

class ProximityVoiceWorldScript : public WorldScript {
public:
    ProximityVoiceWorldScript()
        : WorldScript("twow_proximity_voice_world",
                      { WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_SHUTDOWN, WORLDHOOK_ON_UPDATE,
                        WORLDHOOK_ON_AFTER_CONFIG_LOAD }) {}

    void OnStartup() override {
        ProximityVoiceManager::Instance().Startup();
    }

    void OnShutdown() override {
        ProximityVoiceManager::Instance().Shutdown();
    }

    // Core config reload hook: cleanly stops the active relay/control workers
    // and restarts in the newly configured mode.
    void OnAfterConfigLoad(bool reload) override {
        if (reload) {
            ProximityVoiceManager::Instance().Reload();
        }
    }

    void OnUpdate(uint32 diff) override {
        ProximityVoiceManager::Instance().Update(static_cast<std::uint32_t>(diff));
    }
};

class ProximityVoicePlayerScript : public PlayerScript {
public:
    ProximityVoicePlayerScript()
        : PlayerScript("twow_proximity_voice_player",
                       { PLAYERHOOK_ON_LOGIN, PLAYERHOOK_ON_BEFORE_LOGOUT,
                         PLAYERHOOK_ON_LOGOUT, PLAYERHOOK_ON_MAP_CHANGED }) {}

    void OnLogin(Player* player) override {
        ProximityVoiceManager::Instance().OnPlayerLogin(player);
    }

    void OnBeforeLogout(Player* player) override {
        ProximityVoiceManager::Instance().OnPlayerBeforeLogout(player);
    }

    void OnLogout(Player* player) override {
        ProximityVoiceManager::Instance().OnPlayerLogout(player);
    }

    void OnMapChanged(Player* player) override {
        ProximityVoiceManager::Instance().OnPlayerMapChanged(player);
    }
};

class ProximityVoiceCommandScript : public CommandScript {
public:
    ProximityVoiceCommandScript() : CommandScript("twow_proximity_voice_commands") {}

    std::vector<ChatCommand> GetCommands() const override {
        static std::vector<ChatCommand> commands = BuildCommands();
        return commands;
    }

private:
    static bool HandleVoiceCommand(ChatHandler* handler, char* args) {
        return ProximityVoiceManager::Instance().HandleVoiceCommand(
            handler, args ? std::string(args) : std::string());
    }

    static std::vector<ChatCommand> BuildCommands() {
        std::vector<ChatCommand> commands;
        ChatCommand command("voice", SEC_PLAYER, true,
                            static_cast<ChatCommandHandler>(nullptr),
                            "Proximity voice: .voice status|optin|audience|mute|unmute|mutelist|ignore|unignore|ban|unban",
                            nullptr);
        command.ModuleHandler = &ProximityVoiceCommandScript::HandleVoiceCommand;
        commands.push_back(command);
        return commands;
    }
};

} // namespace

// ---------------------------------------------------------------------------
// ProximityVoiceManager
// ---------------------------------------------------------------------------

ProximityVoiceManager::ProximityVoiceManager()
    : m_mutex(),
      m_config(),
      m_router(),
      m_relay(),
      m_embedded(),
      m_ticketExchange(),
      m_started(false),
      m_relayConfigured(false),
      m_embeddedConfigured(false),
      m_ttsBusToken(0),
      m_dbPersistenceActive(false),
      m_dirty(false),
      m_refreshAccumMs(0),
      m_lastError(),
      m_lastRelayRejected(0),
      m_tracked(),
      m_pendingRelayRevokes(),
      m_lastEmbeddedRouteError(),
      m_totalRoutesMinted(0),
      m_totalTicketsMinted(0),
      m_spatialTickCursor(0) {}

ProximityVoiceManager::~ProximityVoiceManager() {}

ProximityVoiceManager& ProximityVoiceManager::Instance() {
    static ProximityVoiceManager instance;
    return instance;
}

std::uint64_t ProximityVoiceManager::MonoNowMs() {
    const std::chrono::steady_clock::duration d =
        std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(d).count());
}

std::uint64_t ProximityVoiceManager::WallNowMs() {
    const std::chrono::system_clock::duration d =
        std::chrono::system_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(d).count());
}

bool ProximityVoiceManager::ResolveSecretLocked(const std::string& spec,
                                                std::string& outSecret,
                                                std::string& outError) const {
    outSecret.clear();
    outError.clear();
    const std::string trimmed = TrimCopy(spec);
    if (trimmed.compare(0, 4, "env:") != 0) {
        outError = "RelayControlSecret must use env:VAR syntax; literal secrets are rejected";
        return false;
    }
    const std::string variableName = TrimCopy(trimmed.substr(4));
    if (variableName.empty()) {
        outError = "RelayControlSecret env: variable name is empty";
        return false;
    }
    const char* value = std::getenv(variableName.c_str());
    if (!value || !*value) {
        outError = "environment variable " + variableName + " is not set";
        return false;
    }
    const std::string secret(value);
    if (secret.size() < relay_ctrl::kMinControlSecretBytes) {
        outError = "environment variable " + variableName + " is shorter than 32 bytes";
        return false;
    }
    if (secret.size() > relay_ctrl::kMaxControlSecretBytes) {
        outError = "environment variable " + variableName + " is longer than 4096 bytes";
        return false;
    }
    outSecret = secret;
    return true;
}

void ProximityVoiceManager::LoadConfigLocked() {
    ProximityVoiceConfig cfg;
    cfg.enabled = sConfig.GetBoolDefault("ProximityVoice.Enabled", true);

    float range = sConfig.GetFloatDefault("ProximityVoice.MaxRangeYards", kDefaultMaxRangeYards);
    if (!std::isfinite(range) || range < 0.0f) {
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                 "[TwowVoice][CONFIG] ProximityVoice.MaxRangeYards is invalid; using %.1f.",
                 static_cast<double>(kDefaultMaxRangeYards));
        range = kDefaultMaxRangeYards;
    } else if (range > kDefaultMaxRangeYards) {
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                 "[TwowVoice][CONFIG] ProximityVoice.MaxRangeYards=%.2f exceeds 40-yard hard cap; clamping to 40.0.",
                 static_cast<double>(range));
        range = kDefaultMaxRangeYards;
    }
    cfg.maxRangeYards = range;
    cfg.worldChatAudio = sConfig.GetBoolDefault("ProximityVoice.WorldChatAudio", false);

    cfg.relayControlHost = TrimCopy(sConfig.GetStringDefault("ProximityVoice.RelayControlHost", "127.0.0.1"));
    const int32 port = sConfig.GetIntDefault("ProximityVoice.RelayControlPort", 9443);
    if (port <= 0 || port > 65535) {
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                 "[TwowVoice][CONFIG] ProximityVoice.RelayControlPort=%d is invalid; using 9443.", port);
        cfg.relayControlPort = 9443;
    } else {
        cfg.relayControlPort = static_cast<std::uint16_t>(port);
    }

    cfg.relayControlSecretSpec = TrimCopy(sConfig.GetStringDefault(
        "ProximityVoice.RelayControlSecret", "env:TWOW_VOICE_CONTROL_SECRET"));
    cfg.realmNamespace = TrimCopy(sConfig.GetStringDefault("ProximityVoice.RealmNamespace", "twow-realm"));
    if (cfg.realmNamespace.empty()) {
        cfg.realmNamespace = "twow-realm";
    }
    const int32 realmIdValue = sConfig.GetIntDefault("ProximityVoice.RealmId", 1);
    if (realmIdValue <= 0) {
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                 "[TwowVoice][CONFIG] ProximityVoice.RealmId=%d is invalid; using 1.", realmIdValue);
        cfg.realmId = 1;
    } else {
        cfg.realmId = static_cast<std::uint32_t>(realmIdValue);
    }
    const int32 worldserverIdValue = sConfig.GetIntDefault("ProximityVoice.WorldserverId", 1);
    if (worldserverIdValue <= 0) {
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                 "[TwowVoice][CONFIG] ProximityVoice.WorldserverId=%d is invalid; using 1.",
                 worldserverIdValue);
        cfg.worldserverId = 1;
    } else {
        cfg.worldserverId = static_cast<std::uint32_t>(worldserverIdValue);
    }
    cfg.allowRemoteRelayControl = sConfig.GetBoolDefault("ProximityVoice.RelayControlAllowRemote", false);

    cfg.relayMediaHost = TrimCopy(
        sConfig.GetStringDefault("ProximityVoice.RelayMediaHost", cfg.relayControlHost.c_str()));
    if (cfg.relayMediaHost.empty()) {
        cfg.relayMediaHost = cfg.relayControlHost;
    }
    const int32 relayMediaPort = sConfig.GetIntDefault("ProximityVoice.RelayMediaPort", 3725);
    if (relayMediaPort <= 0 || relayMediaPort > 65535) {
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                 "[TwowVoice][CONFIG] ProximityVoice.RelayMediaPort=%d is invalid; using 3725.",
                 relayMediaPort);
        cfg.relayMediaPort = 3725;
    } else {
        cfg.relayMediaPort = static_cast<std::uint16_t>(relayMediaPort);
    }

    // Relay mode selection: Option A (external twow-voice-relay) vs Option B
    // (embedded UDP relay in mangosd; single-process Linux / Windows 11 mode).
    cfg.embeddedRelay = sConfig.GetBoolDefault("ProximityVoice.EmbeddedRelay", true);
    cfg.embeddedMediaBindHost = TrimCopy(
        sConfig.GetStringDefault("ProximityVoice.EmbeddedMediaBindHost", "0.0.0.0"));
    if (cfg.embeddedMediaBindHost.empty()) {
        cfg.embeddedMediaBindHost = "0.0.0.0";
    }
    const int32 embeddedBindPort =
        sConfig.GetIntDefault("ProximityVoice.EmbeddedMediaBindPort", 9442);
    if (embeddedBindPort <= 0 || embeddedBindPort > 65535) {
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                 "[TwowVoice][CONFIG] ProximityVoice.EmbeddedMediaBindPort=%d is invalid; using 9442.",
                 embeddedBindPort);
        cfg.embeddedMediaBindPort = 9442;
    } else {
        cfg.embeddedMediaBindPort = static_cast<std::uint16_t>(embeddedBindPort);
    }
    const int32 requestedEmbeddedFanout =
        sConfig.GetIntDefault("ProximityVoice.EmbeddedMaxFanout",
                              static_cast<int32>(kMaxAudiencePerSpeaker));
    if (requestedEmbeddedFanout > static_cast<int32>(kMaxAudiencePerSpeaker)) {
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                 "[TwowVoice][CONFIG] ProximityVoice.EmbeddedMaxFanout=%d exceeds embedded relay cap %u; clamping to %u.",
                 requestedEmbeddedFanout,
                 static_cast<unsigned>(kMaxAudiencePerSpeaker),
                 static_cast<unsigned>(kMaxAudiencePerSpeaker));
    } else if (requestedEmbeddedFanout < 1) {
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                 "[TwowVoice][CONFIG] ProximityVoice.EmbeddedMaxFanout=%d is invalid; clamping to 1.",
                 requestedEmbeddedFanout);
    }
    cfg.embeddedMaxFanout = static_cast<std::size_t>(ClampU32(
        requestedEmbeddedFanout, 1u, static_cast<std::uint32_t>(kMaxAudiencePerSpeaker)));
    cfg.embeddedAllowCrossInstance =
        sConfig.GetBoolDefault("ProximityVoice.EmbeddedAllowCrossInstance", false);

    cfg.ticketBindHost = TrimCopy(
        sConfig.GetStringDefault("ProximityVoice.TicketBindHost", "127.0.0.1"));
    if (cfg.ticketBindHost.empty()) {
        cfg.ticketBindHost = "127.0.0.1";
    }
    const int32 ticketBindPort = sConfig.GetIntDefault("ProximityVoice.TicketBindPort", 9444);
    if (ticketBindPort < 0 || ticketBindPort > 65535) {
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                 "[TwowVoice][CONFIG] ProximityVoice.TicketBindPort=%d is invalid; ticket exchange disabled.",
                 ticketBindPort);
        cfg.ticketBindPort = 0;
    } else {
        cfg.ticketBindPort = static_cast<std::uint16_t>(ticketBindPort);
    }
    cfg.ticketBindAllowRemote =
        sConfig.GetBoolDefault("ProximityVoice.TicketBindAllowRemote", false);

    cfg.audienceRefreshMs = ClampU32(
        sConfig.GetIntDefault("ProximityVoice.AudienceRefreshMs", 500), 100u, 5000u);
    cfg.ticketTtlMs = ClampU32(
        sConfig.GetIntDefault("ProximityVoice.TicketTtlMs", 15000), 1000u, 30000u);
    cfg.relayRefreshMs = ClampU32(
        sConfig.GetIntDefault("ProximityVoice.RelayRefreshMs", 2000), 1000u, 30000u);
    cfg.shutdownFlushMs = ClampU32(
        sConfig.GetIntDefault("ProximityVoice.ShutdownFlushMs", 500), 0u, 5000u);
    const int32 requestedMaxAudience =
        sConfig.GetIntDefault("ProximityVoice.MaxAudiencePerSpeaker", 64);
    if (requestedMaxAudience > static_cast<int32>(kMaxAudiencePerSpeaker)) {
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                 "[TwowVoice][CONFIG] ProximityVoice.MaxAudiencePerSpeaker=%d exceeds relay-aligned cap %u; clamping to %u.",
                 requestedMaxAudience,
                 static_cast<unsigned>(kMaxAudiencePerSpeaker),
                 static_cast<unsigned>(kMaxAudiencePerSpeaker));
    }
    cfg.maxAudiencePerSpeaker = static_cast<std::size_t>(ClampU32(
        requestedMaxAudience, 1u, static_cast<std::uint32_t>(kMaxAudiencePerSpeaker)));

    const std::string audienceText = TrimCopy(
        sConfig.GetStringDefault("ProximityVoice.DefaultAudience", "everyone"));
    AudienceMode mode = AudienceMode::Everyone;
    if (!ParseAudienceMode(audienceText, mode)) {
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                 "[TwowVoice][CONFIG] ProximityVoice.DefaultAudience='%s' is invalid; using everyone.",
                 audienceText.c_str());
        mode = AudienceMode::Everyone;
    }
    cfg.defaultAudience = mode;
    cfg.allowServerTtsWithoutOptIn = sConfig.GetBoolDefault("ProximityVoice.AllowServerTtsWithoutOptIn", true);
    cfg.speakingIndicatorsEnabled = sConfig.GetBoolDefault("ProximityVoice.SpeakingIndicatorsEnabled", true);
    cfg.debugLogging = sConfig.GetBoolDefault("ProximityVoice.Debug", false);

    // EmbeddedRelay=1 (Option B) is fully in-process and never uses
    // RelayControlClient / TWOW_VOICE_CONTROL_SECRET, so the control secret is
    // neither required nor resolved in that mode. Enabled=0 also skips secret
    // resolution and every socket/thread start (see Startup()).
    if (cfg.embeddedRelay || !cfg.enabled) {
        cfg.relayControlSecret.clear();
    } else {
        std::string secretError;
        if (!ResolveSecretLocked(cfg.relayControlSecretSpec, cfg.relayControlSecret, secretError)) {
            cfg.relayControlSecret.clear();
            m_lastError = secretError;
            sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                     "[TwowVoice][CONFIG] Relay control disabled: %s.", secretError.c_str());
        }
    }
    m_config = cfg;
    if (!m_config.speakingIndicatorsEnabled) {
        for (std::unordered_map<std::uint64_t, TrackedPlayer>::iterator itr = m_tracked.begin();
             itr != m_tracked.end(); ++itr) {
            itr->second.talkerMetaSent.clear();
        }
    }
}

AccountVoicePrefs ProximityVoiceManager::DefaultPrefsLocked() const {
    AccountVoicePrefs prefs;
    // Fail-closed defaults: no implicit microphone or proximity-voice opt-in.
    // An explicit in-game ".voice optin on" is required.
    prefs.voiceEnabled = false;
    prefs.microphoneEnabled = false;
    prefs.spatialEnabled = true;
    prefs.audience = m_config.defaultAudience;
    return prefs;
}

bool ProximityVoiceManager::CheckDatabaseSchemaLocked(std::string& outError) const {
    outError.clear();
    if (!CharacterDatabase) {
        outError = "CharacterDatabase unavailable";
        return false;
    }
    std::unique_ptr<QueryResult> result = CharacterDatabase.Query(
        "SELECT `TABLE_NAME` FROM `information_schema`.`TABLES` "
        "WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` IN ("
        "'twow_voice_schema_migrations','twow_voice_account_prefs','twow_voice_mutes',"
        "'twow_voice_bans','twow_voice_speaker_profiles')");
    if (!result) {
        outError = "schema preflight query failed (information_schema.tables)";
        return false;
    }
    std::set<std::string> found;
    if (result->GetRowCount() > 0) {
        do {
            Field* fields = result->Fetch();
            if (!fields) {
                break;
            }
            found.insert(fields[0].GetCppString());
        } while (result->NextRow());
    }
    static const char* kExpectedTables[] = {
        "twow_voice_schema_migrations",
        "twow_voice_account_prefs",
        "twow_voice_mutes",
        "twow_voice_bans",
        "twow_voice_speaker_profiles"
    };
    std::string missing;
    for (std::size_t i = 0; i < sizeof(kExpectedTables) / sizeof(kExpectedTables[0]); ++i) {
        if (found.find(kExpectedTables[i]) == found.end()) {
            if (!missing.empty()) {
                missing += ", ";
            }
            missing += kExpectedTables[i];
        }
    }
    if (!missing.empty()) {
        outError = "missing twow_voice tables (" + missing + "); run data/sql/characters/001_twow_voice_init.sql";
        return false;
    }
    return true;
}

namespace {

bool VerifyTableReadableWhenEmpty(const char* probeSql) {
    if (!CharacterDatabase || !probeSql) {
        return false;
    }
    std::unique_ptr<QueryResult> probe = CharacterDatabase.Query(probeSql);
    return static_cast<bool>(probe);
}

} // namespace

bool ProximityVoiceManager::LoadDatabaseStateLocked() {
    if (!m_dbPersistenceActive || !CharacterDatabase) {
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                 "[TwowVoice][DB] DB persistence inactive; using fail-closed in-memory defaults.");
        return false;
    }

    const std::uint64_t nowWall = WallNowMs();

    std::unique_ptr<QueryResult> prefsResult = CharacterDatabase.Query(
        "SELECT `account_id`, `voice_enabled`, `spatial_enabled` FROM `twow_voice_account_prefs`");
    std::unique_ptr<QueryResult> mutesResult = CharacterDatabase.Query(
        "SELECT `owner_guid`, `muted_guid` FROM `twow_voice_mutes`");
    std::unique_ptr<QueryResult> bansResult = CharacterDatabase.Query(
        "SELECT `account_id`, `reason`, `banned_by`, "
        "IFNULL(UNIX_TIMESTAMP(`expires_at`), 0) FROM `twow_voice_bans`");

    // vMaNGOS Database::Query() returns nullptr both on SQL failure AND when a
    // SELECT yields 0 rows. Probe empty tables with a single-row aggregate over
    // the expected columns so empty tables stay persistent while schema/DB
    // errors still fail closed.
    const bool prefsOk = prefsResult || VerifyTableReadableWhenEmpty(
        "SELECT COUNT(`account_id`), COUNT(`voice_enabled`), COUNT(`spatial_enabled`) "
        "FROM `twow_voice_account_prefs`");
    const bool mutesOk = mutesResult || VerifyTableReadableWhenEmpty(
        "SELECT COUNT(`owner_guid`), COUNT(`muted_guid`) FROM `twow_voice_mutes`");
    const bool bansOk = bansResult || VerifyTableReadableWhenEmpty(
        "SELECT COUNT(`account_id`), COUNT(`reason`), COUNT(`banned_by`), COUNT(`expires_at`) "
        "FROM `twow_voice_bans`");

    if (!prefsOk || !mutesOk || !bansOk) {
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                 "[TwowVoice][DB] Failed to load one or more twow_voice tables; DB persistence disabled (in-memory fail-closed).");
        return false;
    }

    std::vector<std::pair<std::uint32_t, AccountVoicePrefs> > prefsToLoad;
    std::vector<std::pair<std::uint64_t, std::uint64_t> > mutesToLoad;
    std::vector<BanRecord> bansToLoad;

    if (prefsResult && prefsResult->GetRowCount() > 0) {
        do {
            Field* fields = prefsResult->Fetch();
            if (!fields) {
                break;
            }
            const std::uint32_t accountId = fields[0].GetUInt32();
            if (accountId == 0) {
                continue;
            }
            AccountVoicePrefs prefs = DefaultPrefsLocked();
            prefs.voiceEnabled = fields[1].GetBool();
            // No separate microphone column in schema: voice_enabled=1 is an
            // explicit ".voice optin on" for both listening and microphone;
            // voice_enabled=0 (new schema default) leaves both off.
            prefs.microphoneEnabled = prefs.voiceEnabled;
            prefs.spatialEnabled = fields[2].GetBool();
            prefsToLoad.push_back(std::make_pair(accountId, prefs));
        } while (prefsResult->NextRow());
    }

    if (mutesResult && mutesResult->GetRowCount() > 0) {
        do {
            Field* fields = mutesResult->Fetch();
            if (!fields) {
                break;
            }
            mutesToLoad.push_back(std::make_pair(fields[0].GetUInt64(), fields[1].GetUInt64()));
        } while (mutesResult->NextRow());
    }

    if (bansResult && bansResult->GetRowCount() > 0) {
        do {
            Field* fields = bansResult->Fetch();
            if (!fields) {
                break;
            }
            BanRecord record;
            record.accountId = fields[0].GetUInt32();
            record.reason = fields[1].GetCppString();
            record.bannedBy = fields[2].GetUInt32();
            record.createdAtMs = nowWall;
            const std::uint64_t expiresUnix = fields[3].GetUInt64();
            record.permanent = (expiresUnix == 0);
            record.expiresAtMs = expiresUnix * 1000ULL;
            if (record.accountId != 0 &&
                (record.permanent || record.expiresAtMs > nowWall)) {
                bansToLoad.push_back(record);
            }
        } while (bansResult->NextRow());
    }

    for (std::size_t i = 0; i < prefsToLoad.size(); ++i) {
        m_router.SetAccountPrefs(prefsToLoad[i].first, prefsToLoad[i].second);
    }
    for (std::size_t i = 0; i < mutesToLoad.size(); ++i) {
        m_router.Mute(mutesToLoad[i].first, mutesToLoad[i].second);
    }
    for (std::size_t i = 0; i < bansToLoad.size(); ++i) {
        m_router.LoadBanRecord(bansToLoad[i]);
    }

    sLog.Out(LOG_BASIC, LOG_LVL_MINIMAL,
             "[TwowVoice][DB] Loaded %u account prefs, %u mutes, %u active bans.",
             static_cast<unsigned>(prefsToLoad.size()), static_cast<unsigned>(mutesToLoad.size()),
             static_cast<unsigned>(bansToLoad.size()));
    return true;
}

void ProximityVoiceManager::ApplyEmbeddedRevokeLocked(const RelayRevokeCommand& command) {
    if (!m_embeddedConfigured || !m_embedded.IsRunning() || command.routeId == 0) {
        return;
    }
    bool removed = false;
    std::string error;
    if (!m_embedded.DeleteRoute(command.routeId, m_config.realmId, m_config.worldserverId,
                                &removed, &error)) {
        m_lastError = "embedded relay route delete rejected: " + error;
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                 "[TwowVoice][EMBEDDED-RELAY] Route delete rejected for route=0x%016llx (%s): %s.",
                 static_cast<unsigned long long>(command.routeId),
                 command.reason.c_str(), error.c_str());
    } else if (removed) {
        sLog.Out(LOG_BASIC, LOG_LVL_DETAIL,
                 "[TwowVoice][EMBEDDED-RELAY] Route revoked in-memory: route=0x%016llx reason=%s.",
                 static_cast<unsigned long long>(command.routeId),
                 command.reason.c_str());
    }
}

void ProximityVoiceManager::QueueRevokeLocked(const RelayRevokeCommand& command) {
    if (m_config.embeddedRelay) {
        // Option B: route revocation is pushed directly in-memory; no control
        // TCP queue, no pending retries, no RelayControlClient.
        ApplyEmbeddedRevokeLocked(command);
        return;
    }
    if (m_pendingRelayRevokes.size() >= 4096u) {
        m_pendingRelayRevokes.pop_front();
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                 "[TwowVoice][RELAY] Pending revoke queue overflow; oldest revoke dropped.");
    }
    m_pendingRelayRevokes.push_back(command);
    // Enqueue immediately so revokes are ordered ahead of subsequent set
    // updates and leave the world thread in the same tick.
    FlushPendingRevokesLocked();
}

void ProximityVoiceManager::FlushPendingRevokesLocked() {
    if (m_config.embeddedRelay) {
        return;
    }
    while (!m_pendingRelayRevokes.empty()) {
        if (!m_relay.QueueRevoke(m_pendingRelayRevokes.front())) {
            break;
        }
        m_pendingRelayRevokes.pop_front();
    }
}

void ProximityVoiceManager::RevokeTrackedLocked(std::uint64_t guid, const std::string& reason) {
    if (guid == 0) {
        return;
    }
    // Gate D H6: forget published proximity opt-in state on logout/revoke so
    // sibling modules fail closed instead of reading stale opt-in flags.
    ServerAudioBus::Instance().ClearPlayerProximityOptIn(guid);
    // Invalidate any outstanding ticket-exchange claims immediately on
    // disconnect/logout/map-change/ban/ticket rotation.
    m_ticketExchange.RevokeClaimsForPlayer(guid);
    std::unordered_map<std::uint64_t, TrackedPlayer>::iterator itr = m_tracked.find(guid);
    if (itr != m_tracked.end()) {
        const TrackedPlayer& tracked = itr->second;
        if (tracked.routeId != 0) {
            RelayRevokeCommand command;
            command.playerGuid = guid;
            command.routeId = tracked.routeId;
            command.tokenId = tracked.tokenId;
            command.reason = reason;
            QueueRevokeLocked(command);
        }
        itr->second.spatialSent.clear();
        itr->second.talkerMetaSent.clear();
        m_tracked.erase(itr);
    }
    m_router.RevokePlayer(guid);
    m_router.RemoveRoute(guid);
    m_dirty = true;
}

void ProximityVoiceManager::Startup() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_started) {
        return;
    }
    m_tracked.clear();
    m_pendingRelayRevokes.clear();
    m_lastEmbeddedRouteError.clear();
    m_totalRoutesMinted = 0;
    m_totalTicketsMinted = 0;
    m_spatialTickCursor = 0;
    m_refreshAccumMs = 0;
    m_lastError.clear();
    m_relayConfigured = false;
    m_embeddedConfigured = false;
    m_dbPersistenceActive = false;
    m_lastRelayRejected = 0;
    m_dirty = true;

    LoadConfigLocked();

    RouterConfig routerConfig;
    routerConfig.maxRangeYards = m_config.maxRangeYards;
    routerConfig.worldChatAudio = m_config.worldChatAudio;
    routerConfig.ticketTtlMs = m_config.ticketTtlMs;
    routerConfig.maxTicketTtlMs = 30000u;
    m_router = AudienceRouter(routerConfig);

    m_started = true;
    if (!m_config.enabled) {
        // Enabled=0 short-circuit: not even the DB preflight, relay control,
        // embedded relay, or ticket exchange is started (0 sockets, 0 voice
        // threads, ~0% CPU).
        sLog.Out(LOG_BASIC, LOG_LVL_MINIMAL,
                 "[TwowVoice] Module disabled by configuration (ProximityVoice.Enabled=0: off; no sockets or voice threads started).");
        return;
    }

    std::string schemaError;
    if (!CheckDatabaseSchemaLocked(schemaError)) {
        m_dbPersistenceActive = false;
        m_lastError = "DB schema preflight failed: " + schemaError;
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                 "[TwowVoice][DB] Schema preflight failed: %s. DB persistence disabled; continuing with fail-closed in-memory defaults.",
                 schemaError.c_str());
    } else {
        m_dbPersistenceActive = true;
        if (!LoadDatabaseStateLocked()) {
            m_dbPersistenceActive = false;
            m_lastError = "DB state load failed; DB persistence disabled (in-memory fail-closed defaults)";
        }
    }

    if (m_config.embeddedRelay) {
        // Option B: single-process mangosd mode. EmbeddedRelayServer binds
        // only EmbeddedMediaBindHost:EmbeddedMediaBindPort over UDP and owns
        // one dedicated worker thread. RelayControlClient (TCP) is NOT started
        // and no control secret is required.
        EmbeddedRelayConfig embeddedConfig;
        embeddedConfig.bindHost = m_config.embeddedMediaBindHost;
        embeddedConfig.bindPort = m_config.embeddedMediaBindPort;
        embeddedConfig.maxFanout = m_config.embeddedMaxFanout;
        embeddedConfig.allowCrossInstance = m_config.embeddedAllowCrossInstance;
        embeddedConfig.maxTicketTtlMs = 5000;
        embeddedConfig.maxRoutes = 10000;
        embeddedConfig.speakerPps = kMaxOpusPacketsPerSec;
        embeddedConfig.speakerBurst = kMaxOpusPacketsPerSec;
        embeddedConfig.preAuthPps = 200;
        embeddedConfig.preAuthBurst = 400;
        embeddedConfig.maxPreAuthEntries = 65536;

        std::string embeddedError;
        if (!m_embedded.Configure(embeddedConfig, embeddedError)) {
            m_lastError = "embedded relay configuration rejected: " + embeddedError;
            sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                     "[TwowVoice][EMBEDDED-RELAY] Configuration rejected: %s.",
                     embeddedError.c_str());
        } else if (!m_embedded.Start()) {
            m_embeddedConfigured = true;
            m_lastError = "embedded relay server failed to start";
            sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                     "[TwowVoice][EMBEDDED-RELAY] Failed to start UDP media listener on %s:%u.",
                     m_config.embeddedMediaBindHost.c_str(),
                     static_cast<unsigned>(m_config.embeddedMediaBindPort));
        } else {
            m_embeddedConfigured = true;
            m_embedded.RevokeAllRoutes(m_config.realmId, m_config.worldserverId);
            m_embedded.SetClientSttCallback(
                [](std::uint64_t playerGuid, std::uint64_t seq,
                   const std::uint8_t* opus, std::size_t opusLen, bool isEndOfUtterance) {
                    ServerAudioBus::Instance().NotifyClientSttOpus(
                        playerGuid, seq, opus, opusLen, isEndOfUtterance);
                });
            m_ttsBusToken = ServerAudioBus::Instance().TryClaimTtsSender(
                TransportOwner::ProximityEmbedded,
                ServerAudioBus::kPriorityProximityEmbedded,
                TransportState::Ready,
                [this](std::uint64_t listenerPlayerGuid, std::uint16_t flags,
                       const std::uint8_t* opus, std::size_t opusLen) -> bool {
                    return m_embedded.SendServerTtsOpus(
                        listenerPlayerGuid, flags, opus, opusLen);
                });
            if (m_ttsBusToken == 0) {
                m_lastError = "server audio bus TTS sender claim denied";
                sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                         "[TwowVoice][EMBEDDED-RELAY] ServerAudioBus TTS sender claim denied; server TTS disabled.");
            }
            sLog.Out(LOG_BASIC, LOG_LVL_MINIMAL,
                     "[TwowVoice][EMBEDDED-RELAY] Embedded UDP relay started on %s:%u (Option B single-process Linux/Win11 mode; realmId=%u, worldserverId=%u, maxFanout=%u, allowCrossInstance=%s; RelayControlClient disabled).",
                     m_config.embeddedMediaBindHost.c_str(),
                     static_cast<unsigned>(m_config.embeddedMediaBindPort),
                     static_cast<unsigned>(m_config.realmId),
                     static_cast<unsigned>(m_config.worldserverId),
                     static_cast<unsigned>(m_config.embeddedMaxFanout),
                     m_config.embeddedAllowCrossInstance ? "on" : "off");
        }
    } else if (!m_config.relayControlSecret.empty()) {
        // Option A: external standalone twow-voice-relay over authenticated
        // RelayControlClient TCP control plane.
        RelayControlConfig relayConfig;
        relayConfig.host = m_config.relayControlHost;
        relayConfig.port = m_config.relayControlPort;
        relayConfig.secret = m_config.relayControlSecret;
        relayConfig.realmId = m_config.realmId;
        relayConfig.worldserverId = m_config.worldserverId;
        relayConfig.allowRemoteHost = m_config.allowRemoteRelayControl;
        relayConfig.shutdownFlushMs = m_config.shutdownFlushMs;
        relayConfig.connectTimeoutMs = 2000;
        relayConfig.retryIntervalMs = 1000;
        relayConfig.revokeRetryIntervalMs = 500;
        relayConfig.maxPendingAcks = 2048;
        relayConfig.maxRouteQueue = 2048;
        relayConfig.maxRevokeQueue = 1024;

        std::string error;
        if (!m_relay.Configure(relayConfig, error)) {
            m_lastError = error;
            sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                     "[TwowVoice][RELAY] Control configuration rejected: %s.", error.c_str());
        } else if (!m_relay.Start()) {
            m_lastError = "relay control worker failed to start";
            sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                     "[TwowVoice][RELAY] Control worker failed to start.");
        } else {
            m_relayConfigured = true;
            const std::string bootId = m_relay.BootId();
            RelayRevokeAllCommand revokeAll;
            revokeAll.reason = "startup_boot_change";
            if (!m_relay.QueueRevokeAll(revokeAll)) {
                m_lastError = "failed to queue startup revoke_all";
                sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                         "[TwowVoice][RELAY] Failed to queue startup revoke_all for bootId=%s.",
                         bootId.c_str());
            } else {
                sLog.Out(LOG_BASIC, LOG_LVL_MINIMAL,
                         "[TwowVoice][RELAY] Control worker started for %s:%u (Option A external relay; realmId=%u, worldserverId=%u, realmNamespace=%s, bootId=%s); queued startup revoke_all.",
                         m_config.relayControlHost.c_str(),
                         static_cast<unsigned>(m_config.relayControlPort),
                         static_cast<unsigned>(m_config.realmId),
                         static_cast<unsigned>(m_config.worldserverId),
                         m_config.realmNamespace.c_str(),
                         bootId.c_str());
            }
        }
    } else {
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                 "[TwowVoice][RELAY] Control secret unresolved; external relay control disabled (set ProximityVoice.EmbeddedRelay=1 for Option B embedded mode).");
    }

    // Optional authenticated loopback/private Ticket Exchange side-channel.
    // Default disabled (TicketBindPort = 0).
    if (m_config.ticketBindPort != 0) {
        TicketExchangeConfig exchangeConfig;
        exchangeConfig.bindHost = m_config.ticketBindHost;
        exchangeConfig.bindPort = m_config.ticketBindPort;
        exchangeConfig.relayHost = m_config.relayMediaHost;
        // Embedded mode advertises the actual embedded media listener port;
        // external mode advertises the standalone relay media port.
        exchangeConfig.relayPort = m_config.embeddedRelay
            ? m_config.embeddedMediaBindPort
            : m_config.relayMediaPort;
        exchangeConfig.realmId = m_config.realmId;
        exchangeConfig.claimTtlMs = kTicketClaimDefaultTtlMs;
        exchangeConfig.maxClaims = 4096;
        exchangeConfig.maxConnections = 16;
        exchangeConfig.ioTimeoutMs = 2000;
        exchangeConfig.pollIntervalMs = 50;
        exchangeConfig.allowRemoteBind = m_config.ticketBindAllowRemote;

        std::string exchangeError;
        if (!m_ticketExchange.Configure(exchangeConfig, exchangeError)) {
            m_lastError = "ticket exchange configuration rejected: " + exchangeError;
            sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                     "[TwowVoice][TICKET] Exchange configuration rejected: %s.",
                     exchangeError.c_str());
        } else if (!m_ticketExchange.Start()) {
            m_lastError = "ticket exchange server failed to start";
            sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                     "[TwowVoice][TICKET] Exchange server failed to start on %s:%u.",
                     m_config.ticketBindHost.c_str(),
                     static_cast<unsigned>(m_config.ticketBindPort));
        } else {
            sLog.Out(LOG_BASIC, LOG_LVL_MINIMAL,
                     "[TwowVoice][TICKET] Exchange server started on %s:%u (claimTtl=%ums, relay=%s:%u).",
                     m_config.ticketBindHost.c_str(),
                     static_cast<unsigned>(m_config.ticketBindPort),
                     static_cast<unsigned>(kTicketClaimDefaultTtlMs),
                     m_config.relayMediaHost.c_str(),
                     static_cast<unsigned>(exchangeConfig.relayPort));
        }
    } else if (m_config.embeddedRelay) {
        // EmbeddedRelay=1 with TicketBindPort=0 leaves no V1|TCAP ticket
        // exchange active; proximity already holds the ServerAudioBus TTS
        // slot, so mod-twow-voice-integration cannot start its standalone
        // offload server until the operator configures a ticket bind port.
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                 "[TwowVoice][TICKET] WARNING: ProximityVoice.EmbeddedRelay=1 with ProximityVoice.TicketBindPort=0; "
                 "no V1|TCAP ticket exchange is active. mod-twow-voice-integration will NOT start standalone while "
                 "mod-twow-proximity-voice holds the ServerAudioBus TTS slot; set ProximityVoice.TicketBindPort != 0 "
                 "to enable the ticket exchange.");
    }

    sLog.Out(LOG_BASIC, LOG_LVL_MINIMAL,
             "[TwowVoice] Started: mode=%s, range=%.1f yd, worldChatAudio=%s, defaultAudience=%s.",
             m_config.embeddedRelay
                 ? "embedded(Option B: single-process Linux/Win11, no twow-voice-relay)"
                 : "external(Option A: standalone twow-voice-relay)",
             static_cast<double>(m_config.maxRangeYards),
             m_config.worldChatAudio ? "on" : "off",
             AudienceModeName(m_config.defaultAudience));
}

void ProximityVoiceManager::Shutdown() {
    std::uint32_t flushMs = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_started) {
            return;
        }
        flushMs = m_config.shutdownFlushMs;
        std::vector<std::uint64_t> guids;
        guids.reserve(m_tracked.size());
        for (std::unordered_map<std::uint64_t, TrackedPlayer>::const_iterator itr = m_tracked.begin();
             itr != m_tracked.end(); ++itr) {
            guids.push_back(itr->first);
        }
        for (std::size_t i = 0; i < guids.size(); ++i) {
            RevokeTrackedLocked(guids[i], "shutdown");
            // Gate D H6: clear every tracked player's published opt-in entry.
            ServerAudioBus::Instance().ClearPlayerProximityOptIn(guids[i]);
        }
        FlushPendingRevokesLocked();
        m_started = false;
        m_dirty = false;
    }

    if (m_ttsBusToken != 0) {
        ServerAudioBus::Instance().ReleaseTtsSender(m_ttsBusToken);
        m_ttsBusToken = 0;
    }
    m_embedded.SetClientSttCallback(EmbeddedClientSttFn());
    m_embedded.Stop();
    m_relay.Stop(flushMs);
    m_ticketExchange.Stop();

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_tracked.clear();
        m_pendingRelayRevokes.clear();
        m_lastEmbeddedRouteError.clear();
        m_spatialTickCursor = 0;
        m_router = AudienceRouter(RouterConfig());
        m_relayConfigured = false;
        m_embeddedConfigured = false;
        m_dbPersistenceActive = false;
    }
    sLog.Out(LOG_BASIC, LOG_LVL_MINIMAL, "[TwowVoice] Shutdown complete.");
}

void ProximityVoiceManager::Reload() {
    bool wasStarted = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        wasStarted = m_started;
    }
    if (!wasStarted) {
        return;
    }
    // Stop every socket/worker in the old mode before re-reading config:
    // cleanly transitions Enabled 0/1, EmbeddedRelay 0/1 (Option A <-> B),
    // SpeakingIndicatorsEnabled 0/1, bind host/port, and ticket exchange
    // without leaking sockets or threads.
    Shutdown();
    Startup();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_config.speakingIndicatorsEnabled) {
            for (std::unordered_map<std::uint64_t, TrackedPlayer>::iterator itr = m_tracked.begin();
                 itr != m_tracked.end(); ++itr) {
                itr->second.talkerMetaSent.clear();
            }
        }
    }
}

void ProximityVoiceManager::PruneAndTrackLocked(std::uint64_t /*nowMonoMs*/) {
    const std::uint64_t nowWall = WallNowMs();
    World::SessionMap sessions = sWorld.GetAllSessions();
    std::unordered_map<std::uint64_t, WorldSession*> activeSessions;
    activeSessions.reserve(sessions.size());
    for (World::SessionMap::const_iterator itr = sessions.begin(); itr != sessions.end(); ++itr) {
        WorldSession* session = itr->second;
        if (!session) {
            continue;
        }
        Player* player = session->GetPlayer();
        if (!IsConnectedHumanPlayer(player)) {
            continue;
        }
        const std::uint32_t accountId = session->GetAccountId();
        if (accountId != 0 && m_router.IsBanned(accountId, nowWall)) {
            // Voice-banned accounts are never tracked/re-tracked or minted routes.
            continue;
        }
        const std::uint64_t guid = player->GetObjectGuid().GetRawValue();
        if (guid != 0) {
            activeSessions[guid] = session;
        }
    }

    std::vector<std::uint64_t> toRevokeDisconnected;
    std::vector<std::uint64_t> toRevokeMapChange;
    std::vector<std::uint64_t> toRevokeBanned;
    for (std::unordered_map<std::uint64_t, TrackedPlayer>::const_iterator itr = m_tracked.begin();
         itr != m_tracked.end(); ++itr) {
        if (itr->second.accountId != 0 && m_router.IsBanned(itr->second.accountId, nowWall)) {
            toRevokeBanned.push_back(itr->first);
            continue;
        }
        std::unordered_map<std::uint64_t, WorldSession*>::const_iterator activeItr =
            activeSessions.find(itr->first);
        if (activeItr == activeSessions.end()) {
            toRevokeDisconnected.push_back(itr->first);
            continue;
        }
        Player* player = activeItr->second->GetPlayer();
        if (!player || player->GetMapId() != itr->second.mapId ||
            player->GetInstanceId() != itr->second.instanceId) {
            toRevokeMapChange.push_back(itr->first);
        }
    }
    for (std::size_t i = 0; i < toRevokeBanned.size(); ++i) {
        RevokeTrackedLocked(toRevokeBanned[i], "ban");
    }
    for (std::size_t i = 0; i < toRevokeDisconnected.size(); ++i) {
        RevokeTrackedLocked(toRevokeDisconnected[i], "disconnect_or_logout");
    }
    for (std::size_t i = 0; i < toRevokeMapChange.size(); ++i) {
        RevokeTrackedLocked(toRevokeMapChange[i], "map_change");
    }

    for (std::unordered_map<std::uint64_t, WorldSession*>::const_iterator itr = activeSessions.begin();
         itr != activeSessions.end(); ++itr) {
        Player* player = itr->second->GetPlayer();
        if (!player) {
            continue;
        }
        const std::uint64_t guid = itr->first;
        const std::uint32_t accountId = itr->second->GetAccountId();
        if (accountId != 0 && m_router.IsBanned(accountId, nowWall)) {
            continue;
        }
        if (m_tracked.find(guid) == m_tracked.end()) {
            TrackedPlayer tracked;
            tracked.guid = guid;
            tracked.accountId = accountId;
            tracked.mapId = player->GetMapId();
            tracked.instanceId = player->GetInstanceId();
            const char* rawName = player->GetName();
            tracked.playerName = rawName ? rawName : "";
            m_tracked[guid] = tracked;
            m_dirty = true;
        }
        if (accountId != 0 && !m_router.HasAccountPrefs(accountId)) {
            m_router.SetAccountPrefs(accountId, DefaultPrefsLocked());
        }
    }
}

void ProximityVoiceManager::RefreshAudienceLocked(std::uint64_t nowMonoMs,
                                                  std::uint64_t nowWallMs) {
    std::vector<ActivePlayerEntry> active;
    World::SessionMap sessions = sWorld.GetAllSessions();
    active.reserve(sessions.size());

    for (World::SessionMap::const_iterator itr = sessions.begin(); itr != sessions.end(); ++itr) {
        WorldSession* session = itr->second;
        if (!session) {
            continue;
        }
        Player* player = session->GetPlayer();
        if (!IsConnectedHumanPlayer(player)) {
            continue;
        }
        const std::uint64_t guid = player->GetObjectGuid().GetRawValue();
        if (guid == 0) {
            continue;
        }
        const std::uint32_t accountId = session->GetAccountId();
        if (accountId != 0 && m_router.IsBanned(accountId, nowWallMs)) {
            // Never track, route, ticket, or relay-push voice-banned accounts.
            if (m_tracked.find(guid) != m_tracked.end()) {
                RevokeTrackedLocked(guid, "ban");
            }
            continue;
        }
        if (accountId != 0 && !m_router.HasAccountPrefs(accountId)) {
            m_router.SetAccountPrefs(accountId, DefaultPrefsLocked());
        }
        const AccountVoicePrefs prefs = m_router.GetAccountPrefs(accountId);
        // Gate D H6: publish real server-authoritative opt-in state each refresh.
        ServerAudioBus::Instance().SetPlayerProximityOptIn(
            guid, prefs.voiceEnabled || prefs.microphoneEnabled);

        ActivePlayerEntry entry;
        entry.player = player;
        const char* rawName = player->GetName();
        entry.playerName = rawName ? rawName : "";
        entry.view.guid = guid;
        entry.view.accountId = accountId;
        entry.view.mapId = player->GetMapId();
        entry.view.instanceId = player->GetInstanceId();
        entry.view.x = player->GetPositionX();
        entry.view.y = player->GetPositionY();
        entry.view.z = player->GetPositionZ();
        entry.view.teamId = static_cast<std::uint32_t>(player->GetTeamId());
        entry.view.guildId = player->GetGuildId();
        entry.view.inWorld = player->IsInWorld();
        entry.view.connected = true;
        entry.view.voiceEnabled = prefs.voiceEnabled;
        entry.view.microphoneEnabled = prefs.microphoneEnabled;
        entry.view.audience = prefs.audience;
        active.push_back(entry);
    }

    // Pass 1: compute server-authoritative audiences and rotate routes/tickets
    // when the listener set changes.
    std::vector<RouteUpdate> updates(active.size());
    for (std::size_t i = 0; i < active.size(); ++i) {
        const PlayerVoiceView& speakerView = active[i].view;
        const bool speakerOptedOut =
            !speakerView.voiceEnabled && !speakerView.microphoneEnabled;
        const bool speakerServerTtsStandalone =
            speakerOptedOut && m_config.allowServerTtsWithoutOptIn &&
            m_config.embeddedRelay && m_config.ticketBindPort != 0;
        if (speakerOptedOut && !speakerServerTtsStandalone) {
            // Opted-out humans are never routed; Pass 2 revokes any stale route
            // once instead of minting/revoking a fresh route every refresh.
            continue;
        }
        // Collect eligible listeners with squared center distance, then cap
        // fanout to the nearest MaxAudiencePerSpeaker listeners.
        std::vector<std::pair<double, std::uint64_t> > candidates;
        if (speakerView.voiceEnabled && speakerView.microphoneEnabled) {
            for (std::size_t j = 0; j < active.size(); ++j) {
                if (i == j) {
                    continue;
                }
                const PlayerVoiceView& listenerView = active[j].view;
                // Cheap eligibility pre-filter before expensive social checks
                // (group/raid/visibility/friend/ignore lookups).
                if (!listenerView.voiceEnabled) {
                    continue;
                }
                if (listenerView.mapId != speakerView.mapId ||
                    listenerView.instanceId != speakerView.instanceId) {
                    continue;
                }
                if (!m_router.IsWithinRange(listenerView, speakerView)) {
                    continue;
                }
                const AudienceRelation relation = BuildRelation(
                    active[j].player, active[i].player, listenerView, speakerView);
                if (!m_router.CanHear(listenerView, speakerView, relation, nowWallMs)) {
                    continue;
                }
                const double dx = static_cast<double>(listenerView.x) - static_cast<double>(speakerView.x);
                const double dy = static_cast<double>(listenerView.y) - static_cast<double>(speakerView.y);
                const double dz = static_cast<double>(listenerView.z) - static_cast<double>(speakerView.z);
                candidates.push_back(std::make_pair(dx * dx + dy * dy + dz * dz,
                                                    listenerView.guid));
            }
        }
        std::sort(candidates.begin(), candidates.end(),
                  [](const std::pair<double, std::uint64_t>& a,
                     const std::pair<double, std::uint64_t>& b) {
                      if (a.first != b.first) {
                          return a.first < b.first;
                      }
                      return a.second < b.second;
                  });
        std::vector<std::uint64_t> listeners;
        const std::size_t maxFanout =
            std::min(m_config.maxAudiencePerSpeaker, kMaxAudiencePerSpeaker);
        const std::size_t listenerCount = std::min(candidates.size(), maxFanout);
        listeners.reserve(listenerCount);
        for (std::size_t j = 0; j < listenerCount; ++j) {
            listeners.push_back(candidates[j].second);
        }

        const RouteUpdate update = m_router.UpdateRoute(speakerView.guid, listeners, nowMonoMs);
        updates[i] = update;
        if (!update.changed) {
            continue;
        }
        // Route/audience rotation revokes the old ticket in the router and
        // any outstanding ticket-exchange claims for this player.
        m_ticketExchange.RevokeClaimsForPlayer(speakerView.guid);
        std::unordered_map<std::uint64_t, TrackedPlayer>::iterator trackedItr =
            m_tracked.find(speakerView.guid);
        if (trackedItr == m_tracked.end()) {
            continue;
        }
        TrackedPlayer& tracked = trackedItr->second;
        if (tracked.routeId != 0 && tracked.routeId != update.routeId) {
            RelayRevokeCommand command;
            command.playerGuid = tracked.guid;
            command.routeId = tracked.routeId;
            command.tokenId = tracked.tokenId;
            command.reason = "audience_change";
            QueueRevokeLocked(command);
        }
        tracked.routeId = update.routeId;
        tracked.tokenId = 0;
        tracked.audienceEpoch = update.audienceEpoch;
        tracked.ticketExpiresAtMs = 0;
        tracked.lastRelayPushMs = 0;
        ++m_totalRoutesMinted;
    }

    // Pass 2: mint/rotate scoped tickets and push relay set commands.
    for (std::size_t i = 0; i < active.size(); ++i) {
        const ActivePlayerEntry& entry = active[i];
        std::unordered_map<std::uint64_t, TrackedPlayer>::iterator trackedItr =
            m_tracked.find(entry.view.guid);
        if (trackedItr == m_tracked.end()) {
            continue;
        }
        TrackedPlayer& tracked = trackedItr->second;
        if (tracked.accountId != 0 && m_router.IsBanned(tracked.accountId, nowWallMs)) {
            m_ticketExchange.RevokeClaimsForPlayer(tracked.guid);
            if (tracked.routeId != 0) {
                RelayRevokeCommand command;
                command.playerGuid = tracked.guid;
                command.routeId = tracked.routeId;
                command.tokenId = tracked.tokenId;
                command.reason = "ban";
                QueueRevokeLocked(command);
            }
            m_router.RevokePlayer(tracked.guid);
            m_router.RemoveRoute(tracked.guid);
            tracked.routeId = 0;
            tracked.tokenId = 0;
            tracked.audienceEpoch = 0;
            tracked.ticketExpiresAtMs = 0;
            tracked.lastRelayPushMs = 0;
            tracked.spatialSent.clear();
            tracked.talkerMetaSent.clear();
            continue;
        }
        const AccountVoicePrefs prefs = m_router.GetAccountPrefs(entry.view.accountId);
        const bool serverTtsStandaloneRoute =
            (!prefs.voiceEnabled && !prefs.microphoneEnabled &&
             m_config.allowServerTtsWithoutOptIn &&
             m_config.embeddedRelay &&
             m_config.ticketBindPort != 0);

        if (!prefs.voiceEnabled && !prefs.microphoneEnabled && !serverTtsStandaloneRoute) {
            // Only revoke once when state actually exists; opted-out humans
            // must not trigger per-refresh route/ticket churn.
            RouteState existingRoute;
            const bool hasRouterRoute = m_router.GetRoute(tracked.guid, existingRoute);
            if (tracked.routeId != 0 || tracked.tokenId != 0 || hasRouterRoute) {
                m_ticketExchange.RevokeClaimsForPlayer(tracked.guid);
                if (tracked.routeId != 0) {
                    RelayRevokeCommand command;
                    command.playerGuid = tracked.guid;
                    command.routeId = tracked.routeId;
                    command.tokenId = tracked.tokenId;
                    command.reason = "opt_out";
                    QueueRevokeLocked(command);
                }
                m_router.RevokePlayer(tracked.guid);
                m_router.RemoveRoute(tracked.guid);
                tracked.routeId = 0;
                tracked.tokenId = 0;
                tracked.audienceEpoch = 0;
                tracked.ticketExpiresAtMs = 0;
                tracked.lastRelayPushMs = 0;
            }
            continue;
        }

        if (tracked.routeId == 0 || tracked.audienceEpoch != updates[i].audienceEpoch) {
            continue;
        }

        const std::uint64_t rotateThreshold =
            static_cast<std::uint64_t>(m_config.ticketTtlMs / 3u);
        const bool needMint = (tracked.tokenId == 0) ||
            (tracked.ticketExpiresAtMs == 0) ||
            (nowWallMs + rotateThreshold >= tracked.ticketExpiresAtMs);

        bool freshlyMinted = false;
        if (needMint) {
            if (tracked.tokenId != 0) {
                m_ticketExchange.RevokeClaimsForPlayer(tracked.guid);
                m_router.RevokeTicket(tracked.tokenId);
                tracked.tokenId = 0;
            }
            TicketRequest request;
            request.playerGuid = tracked.guid;
            request.accountId = tracked.accountId;
            request.routeId = tracked.routeId;
            request.realmId = m_config.realmNamespace;
            request.worldserverId = std::to_string(m_config.worldserverId);
            request.mapId = tracked.mapId;
            request.instanceId = tracked.instanceId;
            request.audienceEpoch = tracked.audienceEpoch;
            if (serverTtsStandaloneRoute) {
                // Gate D H6: opted-out standalone STT/TTS route never listens or
                // relays P2P audio, but speakMask allows RELAY_MSG_CLIENT_STT
                // while ServerAudioBus p2pTxAllowed=false blocks P2P media.
                request.listenMask = 0u;
                request.speakMask = TICKET_SCOPE_SPEAK;
            } else {
                request.listenMask = (prefs.voiceEnabled ? TICKET_SCOPE_LISTEN : 0u) |
                                     TICKET_SCOPE_PROXIMITY;
                request.speakMask = (prefs.microphoneEnabled ? TICKET_SCOPE_SPEAK : 0u) |
                                    TICKET_SCOPE_PROXIMITY;
                if (m_config.worldChatAudio) {
                    request.listenMask |= TICKET_SCOPE_WORLD_AUDIO;
                    request.speakMask |= TICKET_SCOPE_WORLD_AUDIO;
                }
            }
            request.ttlMs = m_config.ticketTtlMs;
            // Relay validates issuedAtMs/expiresAtMs against wall-clock epoch ms.
            request.nowMs = nowWallMs;

            VoiceTicket ticket;
            std::string error;
            if (!m_router.MintTicket(request, ticket, error)) {
                m_lastError = "ticket mint failed: " + error;
                tracked.lastRelayPushMs = nowMonoMs;
                continue;
            }
            tracked.tokenId = ticket.tokenId;
            tracked.ticketExpiresAtMs = ticket.expiresAtMs;
            tracked.lastRelayPushMs = 0;
            freshlyMinted = true;
            ++m_totalTicketsMinted;
        }

        const bool needRelayPush = (tracked.lastRelayPushMs == 0) ||
            (nowMonoMs - tracked.lastRelayPushMs >= m_config.relayRefreshMs);
        if (!needRelayPush || tracked.tokenId == 0) {
            continue;
        }

        RouteState routeState;
        if (!m_router.GetRoute(tracked.guid, routeState)) {
            continue;
        }
        VoiceTicket ticket;
        if (!m_router.GetTicket(tracked.tokenId, ticket)) {
            continue;
        }

        if (freshlyMinted && m_ticketExchange.IsRunning() && entry.player != nullptr) {
            std::string tcapMetadata;
            std::string claimErr;
            if (m_ticketExchange.IssueClaimMetadata(
                    ticket, tracked.accountId, tracked.guid, m_config.realmId,
                    nowWallMs, tcapMetadata, kTicketClaimDefaultTtlMs, &claimErr)) {
                entry.player->SendAddonMessage(kAddonPrefix, tcapMetadata);
                if (m_config.debugLogging) {
                    sLog.Out(LOG_BASIC, LOG_LVL_MINIMAL,
                             "[TwowVoice][DBG] Sent V1|TCAP to guid=%llu route=0x%016llx relay=%s:%u ticket=%s:%u listen=%u speak=%u.",
                             static_cast<unsigned long long>(tracked.guid),
                             static_cast<unsigned long long>(tracked.routeId),
                             m_config.relayMediaHost.c_str(),
                             static_cast<unsigned>(m_config.embeddedRelay ? m_config.embeddedMediaBindPort : m_config.relayMediaPort),
                             m_config.ticketBindHost.c_str(),
                             static_cast<unsigned>(m_config.ticketBindPort),
                             (ticket.listenMask & TICKET_SCOPE_LISTEN) ? 1u : 0u,
                             (ticket.speakMask & TICKET_SCOPE_SPEAK) ? 1u : 0u);
                }
            } else if (m_config.debugLogging) {
                sLog.Out(LOG_BASIC, LOG_LVL_MINIMAL,
                         "[TwowVoice][DBG] IssueClaimMetadata failed for guid=%llu: %s.",
                         static_cast<unsigned long long>(tracked.guid), claimErr.c_str());
            }
        }

        RelayRouteSetCommand command;
        command.playerGuid = tracked.guid;
        command.routeId = tracked.routeId;
        command.ticketId = ticket.ticketId;
        command.instanceScope = ticket.instanceScopeId;
        command.routingKeyHex = ticket.routingKeyHex;
        command.keyId = ticket.keyId;
        command.listen = (ticket.listenMask & TICKET_SCOPE_LISTEN) != 0;
        command.speak = (ticket.speakMask & TICKET_SCOPE_SPEAK) != 0;
        command.audienceEpoch = static_cast<std::uint32_t>(tracked.audienceEpoch);
        command.issuedAtMs = ticket.issuedAtMs;
        command.expiresAtMs = ticket.expiresAtMs;
        command.audience.reserve(std::min(routeState.listeners.size(), kMaxAudiencePerSpeaker));
        for (std::size_t j = 0;
             j < routeState.listeners.size() && command.audience.size() < kMaxAudiencePerRoute;
             ++j) {
            if (j >= 254u) {
                break;
            }
            RouteState listenerRoute;
            if (!m_router.GetRoute(routeState.listeners[j], listenerRoute) ||
                listenerRoute.routeId == 0) {
                continue;
            }
            RelayAudienceEntry audienceEntry;
            audienceEntry.routeId = listenerRoute.routeId;
            audienceEntry.talkerId = static_cast<std::uint16_t>(j + 1u);
            audienceEntry.crossInstance = false;
            command.audience.push_back(audienceEntry);
        }

        if (m_config.embeddedRelay) {
            // Option B: push the route directly into the in-process embedded
            // relay core. No RelayControlClient queue / TCP control plane.
            if (!m_embeddedConfigured || !m_embedded.IsRunning()) {
                m_lastError = "embedded relay not running; route set not applied";
                if (m_lastEmbeddedRouteError != "embedded_relay_not_running") {
                    m_lastEmbeddedRouteError = "embedded_relay_not_running";
                    sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                             "[TwowVoice][EMBEDDED-RELAY] Route set skipped for route=0x%016llx (audience=%u): embedded relay not running.",
                             static_cast<unsigned long long>(tracked.routeId),
                             static_cast<unsigned>(command.audience.size()));
                }
            } else {
                EmbeddedRelayRouteSet embeddedRoute;
                embeddedRoute.realmId = m_config.realmId;
                embeddedRoute.worldserverId = m_config.worldserverId;
                embeddedRoute.routeId = command.routeId;
                embeddedRoute.playerGuid = command.playerGuid;
                embeddedRoute.instanceScope = command.instanceScope;
                embeddedRoute.ticketId = command.ticketId;
                embeddedRoute.keyId = command.keyId;
                embeddedRoute.issuedAtMs = command.issuedAtMs;
                embeddedRoute.expiresAtMs = command.expiresAtMs;
                embeddedRoute.listen = command.listen;
                embeddedRoute.speak = command.speak;
                embeddedRoute.audienceEpoch = command.audienceEpoch;
                embeddedRoute.audience.reserve(command.audience.size());
                for (std::size_t j = 0; j < command.audience.size(); ++j) {
                    EmbeddedAudienceEntry entry;
                    entry.targetRouteId = command.audience[j].routeId;
                    entry.talkerId = command.audience[j].talkerId;
                    entry.crossInstance = command.audience[j].crossInstance;
                    embeddedRoute.audience.push_back(entry);
                }
                std::string applyError;
                if (!embedded_relay_detail::DecodeRoutingKeyHex(
                        command.routingKeyHex, embeddedRoute.routingKey)) {
                    applyError = "malformed_routing_key";
                } else {
                    embeddedRoute.hasMediaKey = embedded_relay_detail::DecodeRoutingKeyHex(
                        ticket.mediaKeyHex, embeddedRoute.mediaKey);
                    if (!m_embedded.ApplyRouteSet(embeddedRoute, nowWallMs, &applyError)) {
                        // applyError populated by the embedded core
                    }
                }
                os_random::SecureZero(embeddedRoute.routingKey, sizeof(embeddedRoute.routingKey));
                os_random::SecureZero(embeddedRoute.mediaKey, sizeof(embeddedRoute.mediaKey));
                embeddedRoute.hasMediaKey = false;
                if (!applyError.empty()) {
                    m_lastError = "embedded relay route set rejected: " + applyError;
                    if (m_lastEmbeddedRouteError != applyError) {
                        m_lastEmbeddedRouteError = applyError;
                        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                                 "[TwowVoice][EMBEDDED-RELAY] Route set rejected for route=0x%016llx (audience=%u): %s.",
                                 static_cast<unsigned long long>(tracked.routeId),
                                 static_cast<unsigned>(command.audience.size()),
                                 applyError.c_str());
                    }
                } else {
                    m_lastEmbeddedRouteError.clear();
                }
            }
        } else if (!m_relay.QueueRouteSet(command)) {
            m_lastError = "relay route set enqueue rejected/dropped";
            if (m_relayConfigured && m_relay.IsConnected()) {
                sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                         "[TwowVoice][RELAY] Route set enqueue rejected for route=0x%016llx (audience=%u).",
                         static_cast<unsigned long long>(tracked.routeId),
                         static_cast<unsigned>(command.audience.size()));
            }
        }
        tracked.lastRelayPushMs = nowMonoMs;
    }

    // All tickets for this refresh are minted/rotated; refresh listener roster
    // snapshots so listeners hold each authorized speaker's current mediaKey/keyId.
    m_router.RefreshAuthorizedSpeakerRosters();
    // Gate D: push per-listener spatial distance/bearing for authorized speakers
    // and drop routes that left each listener's audience (bounded per refresh).
    RefreshSpatialAudienceLocked(active, updates, nowMonoMs);
    m_ticketExchange.SweepExpired(nowWallMs);
}

void ProximityVoiceManager::RefreshSpatialAudienceLocked(
    const std::vector<ActivePlayerEntry>& active,
    const std::vector<RouteUpdate>& updates,
    std::uint64_t nowMonoMs) {
    if (updates.size() != active.size()) {
        for (std::unordered_map<std::uint64_t, TrackedPlayer>::iterator it = m_tracked.begin();
             it != m_tracked.end(); ++it) {
            it->second.spatialSent.clear();
            it->second.talkerMetaSent.clear();
        }
        return;
    }

    // Map each currently P2P-authorized speaker's routeId to its active entry.
    // Speakers whose VoiceMode disallows P2P TX (Option 3 "bots") are excluded
    // so any previously sent spatial state is dropped while their route/ticket
    // stays alive for STT+TTS.
    std::unordered_map<std::uint64_t, std::size_t> speakerIndexByRouteId;
    speakerIndexByRouteId.reserve(active.size());
    for (std::size_t i = 0; i < active.size(); ++i) {
        const std::uint64_t routeId = updates[i].routeId;
        if (routeId == 0) {
            continue;
        }
        PlayerVoiceModeSnapshot modeSnap;
        if (ServerAudioBus::Instance().GetPlayerVoiceMode(active[i].view.guid, modeSnap) &&
            !modeSnap.p2pTxAllowed) {
            continue;
        }
        speakerIndexByRouteId[routeId] = i;
    }

    // Clear per-listener spatial state for players no longer active (logout,
    // map change, disconnect, ban) even if a refresh skipped their revocation.
    std::set<std::uint64_t> activeGuids;
    for (std::size_t i = 0; i < active.size(); ++i) {
        activeGuids.insert(active[i].view.guid);
    }
    for (std::unordered_map<std::uint64_t, TrackedPlayer>::iterator it = m_tracked.begin();
         it != m_tracked.end(); ++it) {
        if ((!it->second.spatialSent.empty() || !it->second.talkerMetaSent.empty()) &&
            activeGuids.find(it->first) == activeGuids.end()) {
            it->second.spatialSent.clear();
            it->second.talkerMetaSent.clear();
        }
    }

    const std::size_t activeCount = active.size();
    if (activeCount == 0) {
        m_spatialTickCursor = 0;
        return;
    }
    const std::size_t startOffset = m_spatialTickCursor % activeCount;
    m_spatialTickCursor = (startOffset + 1u) % activeCount;

    std::size_t framesSent = 0;
    for (std::size_t step = 0; step < activeCount; ++step) {
        if (framesSent >= kMaxSpatialFramesPerRefresh) {
            break;
        }
        const std::size_t listenerIndex = (startOffset + step) % activeCount;
        const ActivePlayerEntry& listenerEntry = active[listenerIndex];
        if (listenerEntry.player == nullptr || listenerEntry.view.guid == 0 ||
            !IsConnectedHumanPlayer(listenerEntry.player)) {
            continue;
        }
        std::unordered_map<std::uint64_t, TrackedPlayer>::iterator trackedIt =
            m_tracked.find(listenerEntry.view.guid);
        if (trackedIt == m_tracked.end()) {
            continue;
        }
        TrackedPlayer& listenerTracked = trackedIt->second;
        if (!m_config.speakingIndicatorsEnabled) {
            listenerTracked.talkerMetaSent.clear();
        }

        // Authorized nearby speakers come from this listener's scoped ticket
        // roster, built from current routes/tickets by RefreshAuthorizedSpeakerRosters().
        std::unordered_map<std::uint64_t, DesiredSpatial> desired;
        if (listenerTracked.tokenId != 0) {
            VoiceTicket listenerTicket;
            if (m_router.GetTicket(listenerTracked.tokenId, listenerTicket)) {
                const double listenerOrientation =
                    static_cast<double>(listenerEntry.player->GetOrientation());
                for (std::size_t s = 0; s < listenerTicket.authorizedSpeakers.size(); ++s) {
                    const std::uint64_t speakerRouteId =
                        listenerTicket.authorizedSpeakers[s].routeId;
                    if (speakerRouteId == 0) {
                        continue;
                    }
                    std::unordered_map<std::uint64_t, std::size_t>::const_iterator sit =
                        speakerIndexByRouteId.find(speakerRouteId);
                    if (sit == speakerIndexByRouteId.end()) {
                        continue;
                    }
                    const PlayerVoiceView& speakerView = active[sit->second].view;
                    const PlayerVoiceView& listenerView = listenerEntry.view;
                    const double dx = static_cast<double>(speakerView.x) -
                                      static_cast<double>(listenerView.x);
                    const double dy = static_cast<double>(speakerView.y) -
                                      static_cast<double>(listenerView.y);
                    const double dz = static_cast<double>(speakerView.z) -
                                      static_cast<double>(listenerView.z);
                    const double distanceYards = std::sqrt(dx * dx + dy * dy + dz * dz);
                    const double worldAngle = std::atan2(dy, dx);
                    const double rel =
                        WrapSpatialAnglePi(worldAngle - listenerOrientation);
                    // AudioHost::ComputeProximityGains: bearing 0 center,
                    // +pi/2 pans right, -pi/2 pans left => bearing = -rel.
                    const double bearingRad = WrapSpatialAnglePi(-rel);
                    if (!std::isfinite(distanceYards) || !std::isfinite(bearingRad)) {
                        continue;
                    }
                    DesiredSpatial entry;
                    entry.distYd = static_cast<float>(distanceYards);
                    entry.bearingRad = static_cast<float>(bearingRad);
                    entry.speakerIndex = sit->second;
                    desired[speakerRouteId] = entry;
                }
            }
        }

        // Drop previously advertised speaker routeIds that are no longer in
        // this listener's audience (speaker opt-out/disconnect/mode switch/
        // route rotation/revocation).
        for (std::unordered_map<std::uint64_t, SpatialSentState>::iterator sentIt =
                 listenerTracked.spatialSent.begin();
             sentIt != listenerTracked.spatialSent.end();) {
            if (desired.find(sentIt->first) == desired.end()) {
                if (framesSent >= kMaxSpatialFramesPerRefresh) {
                    break;
                }
                const std::string dropFrame = FormatSpatialDropFrame(sentIt->first);
                if (dropFrame.size() + 4u <= kMaxAddonFrameBytes) {
                    listenerEntry.player->SendAddonMessage(kAddonPrefix, dropFrame);
                    ++framesSent;
                }
                listenerTracked.talkerMetaSent.erase(sentIt->first);
                sentIt = listenerTracked.spatialSent.erase(sentIt);
            } else {
                ++sentIt;
            }
        }
        if (m_config.speakingIndicatorsEnabled) {
            for (std::unordered_set<std::uint64_t>::iterator metaIt =
                     listenerTracked.talkerMetaSent.begin();
                 metaIt != listenerTracked.talkerMetaSent.end();) {
                if (desired.find(*metaIt) == desired.end() &&
                    listenerTracked.spatialSent.find(*metaIt) == listenerTracked.spatialSent.end()) {
                    metaIt = listenerTracked.talkerMetaSent.erase(metaIt);
                } else {
                    ++metaIt;
                }
            }
        }
        if (framesSent >= kMaxSpatialFramesPerRefresh) {
            break;
        }

        for (std::unordered_map<std::uint64_t, DesiredSpatial>::const_iterator dit =
                 desired.begin();
             dit != desired.end(); ++dit) {
            const std::uint64_t speakerRouteId = dit->first;
            const DesiredSpatial& want = dit->second;
            if (m_config.speakingIndicatorsEnabled &&
                listenerTracked.talkerMetaSent.find(speakerRouteId) ==
                    listenerTracked.talkerMetaSent.end()) {
                if (framesSent >= kMaxSpatialFramesPerRefresh) {
                    break;
                }
                const ActivePlayerEntry& speakerEntry = active[want.speakerIndex];
                const std::string talkerFrame = FormatTalkerFrame(
                    speakerRouteId, speakerEntry.view.guid, speakerEntry.playerName);
                if (!talkerFrame.empty() &&
                    talkerFrame.size() + 4u <= kMaxAddonFrameBytes) {
                    listenerEntry.player->SendAddonMessage(kAddonPrefix, talkerFrame);
                    ++framesSent;
                    listenerTracked.talkerMetaSent.insert(speakerRouteId);
                }
            }
            bool needSend = false;
            std::unordered_map<std::uint64_t, SpatialSentState>::const_iterator prev =
                listenerTracked.spatialSent.find(speakerRouteId);
            if (prev == listenerTracked.spatialSent.end()) {
                needSend = true;
            } else {
                const double movedYards = std::fabs(
                    static_cast<double>(want.distYd) -
                    static_cast<double>(prev->second.distYd));
                const double rotatedRad = std::fabs(WrapSpatialAnglePi(
                    static_cast<double>(want.bearingRad) -
                    static_cast<double>(prev->second.bearingRad)));
                const std::uint64_t elapsedMs =
                    (nowMonoMs >= prev->second.lastSentMs)
                        ? (nowMonoMs - prev->second.lastSentMs)
                        : kSpatialKeepaliveMs;
                if (movedYards >= kSpatialMoveYardsThreshold ||
                    rotatedRad >= kSpatialRotateRadThreshold ||
                    elapsedMs >= kSpatialKeepaliveMs) {
                    needSend = true;
                }
            }
            if (!needSend) {
                continue;
            }
            if (framesSent >= kMaxSpatialFramesPerRefresh) {
                break;
            }
            double bearingForWire = static_cast<double>(want.bearingRad);
            if (std::fabs(bearingForWire) < 0.005) {
                bearingForWire = 0.0;
            }
            const std::string frame = FormatSpatialFrame(
                speakerRouteId, static_cast<double>(want.distYd), bearingForWire);
            if (frame.size() + 4u <= kMaxAddonFrameBytes) {
                listenerEntry.player->SendAddonMessage(kAddonPrefix, frame);
                ++framesSent;
            }
            SpatialSentState sentState;
            sentState.distYd = want.distYd;
            sentState.bearingRad = want.bearingRad;
            sentState.lastSentMs = nowMonoMs;
            listenerTracked.spatialSent[speakerRouteId] = sentState;
        }
        if (framesSent >= kMaxSpatialFramesPerRefresh) {
            break;
        }
    }
}

void ProximityVoiceManager::UpdateRelayStatusLocked() {
    const RelayControlStats stats = m_relay.GetStats();
    if (stats.rejected > m_lastRelayRejected) {
        const std::uint64_t delta = stats.rejected - m_lastRelayRejected;
        m_lastRelayRejected = stats.rejected;
        m_lastError = "relay rejected control command";
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                 "[TwowVoice][RELAY] Relay rejected %llu control command(s) (total=%llu).",
                 static_cast<unsigned long long>(delta),
                 static_cast<unsigned long long>(stats.rejected));
    }
}

void ProximityVoiceManager::Update(std::uint32_t diffMs) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_started || !m_config.enabled) {
        return;
    }
    const std::uint64_t nowMono = MonoNowMs();
    const std::uint64_t nowWall = WallNowMs();

    // Every tick: revoke abruptly disconnected sessions (within 1 tick, despite
    // ForcePlayerLogoutDelay's 10/20s logout grace window) and detect map moves.
    PruneAndTrackLocked(nowMono);

    const std::uint32_t delta = (diffMs > 60000u) ? 60000u : diffMs;
    if (m_refreshAccumMs < 60000u) {
        m_refreshAccumMs += delta;
    }
    if (m_dirty || m_refreshAccumMs >= m_config.audienceRefreshMs) {
        m_refreshAccumMs = 0;
        m_dirty = false;
        RefreshAudienceLocked(nowMono, nowWall);
    }

    m_router.SweepExpired(nowWall);
    FlushPendingRevokesLocked();
    UpdateRelayStatusLocked();
}

void ProximityVoiceManager::OnPlayerLogin(Player* player) {
    if (!player) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_started || !m_config.enabled) {
        return;
    }
    WorldSession* session = player->GetSession();
    const std::uint64_t guid = player->GetObjectGuid().GetRawValue();
    const std::uint32_t accountId = session ? session->GetAccountId() : 0;
    if (accountId != 0 && !m_router.HasAccountPrefs(accountId)) {
        m_router.SetAccountPrefs(accountId, DefaultPrefsLocked());
    }
    if (guid != 0) {
        const AccountVoicePrefs prefs = m_router.GetAccountPrefs(accountId);
        // Gate D H6: publish loaded/default opt-in state on login.
        ServerAudioBus::Instance().SetPlayerProximityOptIn(
            guid, prefs.voiceEnabled || prefs.microphoneEnabled);
    }
    m_dirty = true;
}

void ProximityVoiceManager::OnPlayerBeforeLogout(Player* player) {
    if (!player) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_started) {
        return;
    }
    RevokeTrackedLocked(player->GetObjectGuid().GetRawValue(), "logout");
    FlushPendingRevokesLocked();
}

void ProximityVoiceManager::OnPlayerLogout(Player* player) {
    if (!player) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_started) {
        return;
    }
    RevokeTrackedLocked(player->GetObjectGuid().GetRawValue(), "logout");
    FlushPendingRevokesLocked();
}

void ProximityVoiceManager::OnPlayerMapChanged(Player* player) {
    if (!player) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_started || !m_config.enabled) {
        return;
    }
    RevokeTrackedLocked(player->GetObjectGuid().GetRawValue(), "map_change");
    FlushPendingRevokesLocked();
}

ProximityVoiceStatus ProximityVoiceManager::GetStatus() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    ProximityVoiceStatus status;
    status.enabled = m_config.enabled;
    status.started = m_started;
    status.relayConfigured = m_relayConfigured;
    status.relayRunning = m_relay.IsRunning();
    status.relayConnected = m_relay.IsConnected();
    status.embeddedRelay = m_config.embeddedRelay;
    status.embeddedRelayConfigured = m_embeddedConfigured;
    status.embeddedRelayRunning = m_config.embeddedRelay && m_embedded.IsRunning();
    status.embeddedMediaBindHost = m_config.embeddedMediaBindHost;
    status.embeddedMediaBindPort = m_config.embeddedMediaBindPort;
    status.embeddedMaxFanout = m_config.embeddedMaxFanout;
    status.embeddedAllowCrossInstance = m_config.embeddedAllowCrossInstance;
    status.embeddedRoutes = m_config.embeddedRelay ? m_embedded.ActiveRouteCount() : 0;
    const EmbeddedRelayStats embeddedStats = m_embedded.GetStats();
    status.embeddedForwardedDatagrams = embeddedStats.forwardedDatagrams;
    status.embeddedBadTag = embeddedStats.badTag;
    status.embeddedReplayRejected = embeddedStats.replayRejected;
    status.dbPersistenceActive = m_dbPersistenceActive;
    status.maxRangeYards = m_config.maxRangeYards;
    status.worldChatAudio = m_config.worldChatAudio;
    status.realmId = m_config.realmId;
    status.worldserverId = m_config.worldserverId;
    status.realmNamespace = m_config.realmNamespace;
    status.trackedPlayers = m_tracked.size();
    status.activeRoutes = m_router.RouteCount();
    status.activeTickets = m_router.ActiveTicketCount();
    status.activeBans = m_router.ListActiveBans(WallNowMs()).size();
    status.pendingRelayRevokes = m_pendingRelayRevokes.size();
    status.totalRoutesMinted = m_totalRoutesMinted;
    status.totalTicketsMinted = m_totalTicketsMinted;
    const TicketExchangeStats exchangeStats = m_ticketExchange.GetStats();
    status.ticketExchangeRunning = exchangeStats.running;
    status.ticketBindPort = m_config.ticketBindPort;
    status.activeTicketClaims = exchangeStats.activeClaims;
    status.ticketClaimsRedeemed = exchangeStats.claimsRedeemed;
    status.ticketClaimsRejected = exchangeStats.claimsRejected;
    const RelayControlStats relayStats = m_relay.GetStats();
    status.relaySent = relayStats.sent;
    status.relayAcked = relayStats.acked;
    status.relayDropped = relayStats.dropped;
    status.relayRejected = relayStats.rejected;
    status.lastError = m_lastError;
    return status;
}

bool ProximityVoiceManager::IsEnabled() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_config.enabled && m_started;
}

std::string ProximityVoiceManager::RealmNamespace() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_config.realmNamespace;
}

std::uint32_t ProximityVoiceManager::RealmId() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_config.realmId;
}

std::uint32_t ProximityVoiceManager::WorldserverId() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_config.worldserverId;
}

bool ProximityVoiceManager::GetPlayerTicket(std::uint64_t playerGuid, VoiceTicket& outTicket) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::unordered_map<std::uint64_t, TrackedPlayer>::const_iterator itr =
        m_tracked.find(playerGuid);
    if (itr == m_tracked.end() || itr->second.tokenId == 0) {
        return false;
    }
    return m_router.GetTicket(itr->second.tokenId, outTicket);
}

bool ProximityVoiceManager::GetPlayerTicketClaimMetadata(std::uint64_t playerGuid,
                                                         std::string& outMetadata) {
    outMetadata.clear();
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_started || !m_config.enabled || !m_ticketExchange.IsRunning()) {
        return false;
    }
    std::unordered_map<std::uint64_t, TrackedPlayer>::const_iterator itr =
        m_tracked.find(playerGuid);
    if (itr == m_tracked.end() || itr->second.tokenId == 0) {
        return false;
    }
    VoiceTicket ticket;
    if (!m_router.GetTicket(itr->second.tokenId, ticket)) {
        return false;
    }
    const std::uint64_t nowWall = WallNowMs();
    if (ticket.expiresAtMs == 0 || nowWall >= ticket.expiresAtMs) {
        return false;
    }
    std::string error;
    const bool ok = m_ticketExchange.IssueClaimMetadata(
        ticket, itr->second.accountId, playerGuid, m_config.realmId,
        nowWall, outMetadata, kTicketClaimDefaultTtlMs, &error);
    if (!ok) {
        m_lastError = "ticket claim issue failed: " + error;
        outMetadata.clear();
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// .voice commands
// ---------------------------------------------------------------------------

bool ProximityVoiceManager::HandleVoiceCommand(ChatHandler* handler, const std::string& arguments) {
    if (!handler) {
        return false;
    }

    const std::vector<std::string> tokens = SplitWhitespace(arguments);
    const std::string subcommand = tokens.empty() ? std::string("status") : LowerCopy(tokens[0]);
    Player* player = (handler->GetSession() != nullptr) ? handler->GetSession()->GetPlayer() : nullptr;
    const bool console = (handler->GetSession() == nullptr);
    const bool isGm = console || (handler->GetSession()->GetSecurity() >= SEC_GAMEMASTER);

    if (subcommand == "help" || subcommand == "?") {
        handler->SendSysMessage(
            "Usage: .voice status | optin on|off | audience <everyone|faction|party|raid|guild|friends|off> | "
            "mute <player> | unmute <player> | mutelist | ignore <player> | unignore <player> | "
            "ban <player> <minutes|perm> [reason] | unban <player>");
        return true;
    }

    if (subcommand == "status") {
        ProximityVoiceStatus status = GetStatus();
        std::ostringstream oss;
        const char* modeText = "off(Enabled=0: no sockets or voice threads)";
        if (status.enabled) {
            modeText = status.embeddedRelay
                ? "embedded(Option B: single-process Linux/Win11; no twow-voice-relay)"
                : "external(Option A: standalone twow-voice-relay)";
        }
        oss << "TwowVoice: " << (status.enabled ? "enabled" : "disabled")
            << ", mode=" << modeText
            << ", started=" << (status.started ? "yes" : "no")
            << ", range=" << status.maxRangeYards << "yd"
            << ", worldChatAudio=" << (status.worldChatAudio ? "on" : "off")
            << ", realm=" << status.realmNamespace
            << "(realmId=" << status.realmId << ",ws=" << status.worldserverId << ")"
            << ", relay=";
        if (status.embeddedRelay) {
            oss << (status.embeddedRelayRunning
                        ? "embedded(Option B)"
                        : (status.embeddedRelayConfigured
                               ? "embedded-stopped(Option B)"
                               : "embedded-notConfigured(Option B)"));
        } else {
            oss << (status.relayConnected
                        ? "connected"
                        : (status.relayConfigured ? "disconnected" : "disabled(Option A)"));
        }
        oss << ", ticketExchange=" << (status.ticketExchangeRunning ? "running" : "disabled")
            << ", claims=" << status.activeTicketClaims
            << ", db=" << (status.dbPersistenceActive ? "active" : "in-memory")
            << ", tracked=" << status.trackedPlayers
            << ", routes=" << status.activeRoutes
            << ", tickets=" << status.activeTickets
            << ", bans=" << status.activeBans
            << ", pendingRevokes=" << status.pendingRelayRevokes;
        if (status.embeddedRelay) {
            oss << ", embeddedBind=" << status.embeddedMediaBindHost
                << ":" << status.embeddedMediaBindPort
                << ", embeddedMaxFanout=" << status.embeddedMaxFanout
                << ", embeddedCrossInstance=" << (status.embeddedAllowCrossInstance ? "on" : "off")
                << ", embeddedRoutes=" << status.embeddedRoutes
                << ", embeddedForwarded=" << status.embeddedForwardedDatagrams
                << ", embeddedBadTag=" << status.embeddedBadTag
                << ", embeddedReplayRejected=" << status.embeddedReplayRejected;
        }
        oss << ", relayAcked=" << status.relayAcked
            << ", relayRejected=" << status.relayRejected
            << ", relaySent=" << status.relaySent;
        if (!status.lastError.empty()) {
            oss << ", lastError=" << status.lastError;
        }
        handler->SendSysMessage(oss.str().c_str());
        if (player) {
            const std::uint64_t guid = player->GetObjectGuid().GetRawValue();
            const std::uint32_t accountId = player->GetSession() ? player->GetSession()->GetAccountId() : 0;
            AccountVoicePrefs prefs;
            VoiceTicket ticket;
            bool hasTicket = false;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                prefs = m_router.GetAccountPrefs(accountId);
                std::unordered_map<std::uint64_t, TrackedPlayer>::const_iterator trackedItr =
                    m_tracked.find(guid);
                if (trackedItr != m_tracked.end() && trackedItr->second.tokenId != 0) {
                    hasTicket = m_router.GetTicket(trackedItr->second.tokenId, ticket);
                }
            }
            std::ostringstream mine;
            mine << "You: voice=" << (prefs.voiceEnabled ? "on" : "off")
                 << ", microphone=" << (prefs.microphoneEnabled ? "on" : "off")
                 << ", spatial=" << (prefs.spatialEnabled ? "on" : "off")
                 << ", audience=" << AudienceModeName(prefs.audience)
                 << ", guid=0x" << std::hex << guid << std::dec;
            if (hasTicket) {
                mine << ", route=0x" << std::hex << ticket.routeId
                     << ", token=0x" << ticket.tokenId
                     << ", expiresInMs=" << std::dec
                     << (ticket.expiresAtMs > WallNowMs() ? (ticket.expiresAtMs - WallNowMs()) : 0);
            } else {
                mine << ", route=none";
            }
            handler->SendSysMessage(mine.str().c_str());
        }
        return true;
    }

    if (!player) {
        handler->SendSysMessage("This .voice command requires an in-game character.");
        return true;
    }

    const std::uint64_t ownerGuid = player->GetObjectGuid().GetRawValue();
    const std::uint32_t accountId = player->GetSession() ? player->GetSession()->GetAccountId() : 0;

    if (subcommand == "optin") {
        if (tokens.size() < 2) {
            handler->SendSysMessage("Usage: .voice optin on|off");
            return true;
        }
        const std::string mode = LowerCopy(tokens[1]);
        if (mode != "on" && mode != "off") {
            handler->SendSysMessage("Usage: .voice optin on|off");
            return true;
        }
        const bool enable = (mode == "on");
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (!m_started || !m_config.enabled) {
                handler->SendSysMessage("Proximity voice is disabled on this server.");
                return true;
            }
            AccountVoicePrefs prefs = m_router.GetAccountPrefs(accountId);
            prefs.voiceEnabled = enable;
            prefs.microphoneEnabled = enable;
            m_router.SetAccountPrefs(accountId, prefs);
            m_dirty = true;
            if (m_dbPersistenceActive && CharacterDatabase) {
                if (!CharacterDatabase.PExecute(
                        "INSERT INTO `twow_voice_account_prefs` (`account_id`, `voice_enabled`) "
                        "VALUES (%u, %u) ON DUPLICATE KEY UPDATE `voice_enabled` = %u",
                        accountId, enable ? 1u : 0u, enable ? 1u : 0u)) {
                    sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                             "[TwowVoice][DB] Failed to enqueue account pref write for account %u.",
                             static_cast<unsigned>(accountId));
                }
            }
        }
        // Gate D H6: publish explicit `.voice optin on|off` change immediately.
        ServerAudioBus::Instance().SetPlayerProximityOptIn(ownerGuid, enable);
        handler->SendSysMessage(enable
            ? "Proximity voice opted in (listening + microphone enabled)."
            : "Proximity voice opted out (listening + microphone disabled).");
        if (m_config.debugLogging) {
            sLog.Out(LOG_BASIC, LOG_LVL_MINIMAL,
                     "[TwowVoice][DBG] .voice optin=%s account=%u guid=%llu",
                     enable ? "on" : "off",
                     static_cast<unsigned>(accountId),
                     static_cast<unsigned long long>(ownerGuid));
        }
        return true;
    }

    if (subcommand == "audience") {
        if (tokens.size() < 2) {
            handler->SendSysMessage("Usage: .voice audience <everyone|faction|party|raid|guild|friends|off>");
            return true;
        }
        AudienceMode mode = AudienceMode::Everyone;
        if (!ParseAudienceMode(tokens[1], mode)) {
            handler->SendSysMessage("Usage: .voice audience <everyone|faction|party|raid|guild|friends|off>");
            return true;
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (!m_started || !m_config.enabled) {
                handler->SendSysMessage("Proximity voice is disabled on this server.");
                return true;
            }
            AccountVoicePrefs prefs = m_router.GetAccountPrefs(accountId);
            prefs.audience = mode;
            m_router.SetAccountPrefs(accountId, prefs);
            m_dirty = true;
        }
        std::string reply = "Proximity voice audience set to ";
        reply += AudienceModeName(mode);
        reply += ".";
        handler->SendSysMessage(reply.c_str());
        return true;
    }

    if (subcommand == "mute" || subcommand == "unmute" || subcommand == "ignore" || subcommand == "unignore") {
        if (tokens.size() < 2) {
            handler->SendSysMessage("Usage: .voice mute|unmute|ignore|unignore <player>");
            return true;
        }
        ObjectGuid targetGuid;
        std::string targetName;
        if (!ResolveTargetGuid(tokens[1], targetGuid, targetName)) {
            handler->SendSysMessage("Player not found.");
            return true;
        }
        if (targetGuid == player->GetObjectGuid()) {
            handler->SendSysMessage("You cannot target yourself.");
            return true;
        }
        const std::uint64_t targetRaw = targetGuid.GetRawValue();

        if (subcommand == "mute" || subcommand == "unmute") {
            const bool mute = (subcommand == "mute");
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (!m_started || !m_config.enabled) {
                    handler->SendSysMessage("Proximity voice is disabled on this server.");
                    return true;
                }
                if (mute) {
                    m_router.Mute(ownerGuid, targetRaw);
                } else {
                    m_router.Unmute(ownerGuid, targetRaw);
                }
                m_dirty = true;
                if (m_dbPersistenceActive && CharacterDatabase) {
                    if (mute) {
                        if (!CharacterDatabase.PExecute(
                                "REPLACE INTO `twow_voice_mutes` (`owner_guid`, `muted_guid`) VALUES (" UI64FMTD ", " UI64FMTD ")",
                                static_cast<std::uint64_t>(ownerGuid), static_cast<std::uint64_t>(targetRaw))) {
                            sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                                     "[TwowVoice][DB] Failed to enqueue mute write.");
                        }
                    } else {
                        if (!CharacterDatabase.PExecute(
                                "DELETE FROM `twow_voice_mutes` WHERE `owner_guid` = " UI64FMTD " AND `muted_guid` = " UI64FMTD,
                                static_cast<std::uint64_t>(ownerGuid), static_cast<std::uint64_t>(targetRaw))) {
                            sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                                     "[TwowVoice][DB] Failed to enqueue unmute write.");
                        }
                    }
                }
            }
            std::string reply = mute ? "Voice-muted " : "Voice-unmuted ";
            reply += targetName.empty() ? tokens[1] : targetName;
            reply += ".";
            handler->SendSysMessage(reply.c_str());
            return true;
        }

        PlayerSocial* social = player->FindSocial();
        if (!social) {
            handler->SendSysMessage("Social list unavailable for this character.");
            return true;
        }
        if (subcommand == "ignore") {
            bool alreadyIgnored = false;
            bool listFull = false;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (!m_started || !m_config.enabled) {
                    handler->SendSysMessage("Proximity voice is disabled on this server.");
                    return true;
                }
                alreadyIgnored = social->HasIgnore(targetGuid);
                if (!alreadyIgnored) {
                    if (!social->AddToSocialList(targetGuid, true)) {
                        listFull = true;
                    } else {
                        m_dirty = true;
                    }
                }
            }
            if (alreadyIgnored) {
                handler->SendSysMessage("Player is already ignored.");
                return true;
            }
            if (listFull) {
                handler->SendSysMessage("Ignore list is full.");
                return true;
            }
            social->SendIgnoreList();
        } else {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (!m_started || !m_config.enabled) {
                    handler->SendSysMessage("Proximity voice is disabled on this server.");
                    return true;
                }
                social->RemoveFromSocialList(targetGuid, true);
                m_dirty = true;
            }
            social->SendIgnoreList();
        }
        std::string reply = (subcommand == "ignore") ? "Ignored " : "Unignored ";
        reply += targetName.empty() ? tokens[1] : targetName;
        reply += " (also blocks proximity voice).";
        handler->SendSysMessage(reply.c_str());
        return true;
    }

    if (subcommand == "mutelist") {
        std::vector<std::uint64_t> mutes;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            mutes = m_router.ListMutes(ownerGuid);
        }
        if (mutes.empty()) {
            handler->SendSysMessage("Your voice mute list is empty.");
            return true;
        }
        std::ostringstream oss;
        oss << "Voice mutes (" << mutes.size() << "):";
        for (std::size_t i = 0; i < mutes.size() && i < 50; ++i) {
            oss << " 0x" << std::hex << mutes[i] << std::dec;
            if (Player* online = ObjectAccessor::FindPlayer(ObjectGuid(mutes[i]))) {
                oss << "(" << online->GetName() << ")";
            }
        }
        handler->SendSysMessage(oss.str().c_str());
        return true;
    }

    if (subcommand == "ban" || subcommand == "unban") {
        if (!isGm) {
            handler->SendSysMessage("You are not allowed to use .voice ban/unban.");
            return true;
        }
        if (tokens.size() < 2) {
            handler->SendSysMessage("Usage: .voice ban <player> <minutes|perm> [reason] | .voice unban <player>");
            return true;
        }
        ObjectGuid targetGuid;
        std::string targetName;
        if (!ResolveTargetGuid(tokens[1], targetGuid, targetName)) {
            handler->SendSysMessage("Player not found.");
            return true;
        }
        std::string resolvedName = targetName;
        const std::uint32_t targetAccount = ResolveAccountId(targetGuid, resolvedName);
        if (targetAccount == 0) {
            handler->SendSysMessage("Unable to resolve the target account.");
            return true;
        }
        if (subcommand == "unban") {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (!m_started || !m_config.enabled) {
                    handler->SendSysMessage("Proximity voice is disabled on this server.");
                    return true;
                }
                m_router.ClearBan(targetAccount);
                m_dirty = true;
                if (m_dbPersistenceActive && CharacterDatabase) {
                    if (!CharacterDatabase.PExecute(
                            "DELETE FROM `twow_voice_bans` WHERE `account_id` = %u", targetAccount)) {
                        sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                                 "[TwowVoice][DB] Failed to enqueue unban write for account %u.",
                                 static_cast<unsigned>(targetAccount));
                    }
                }
            }
            handler->SendSysMessage("Proximity voice ban cleared for account.");
            return true;
        }

        if (tokens.size() < 3) {
            handler->SendSysMessage("Usage: .voice ban <player> <minutes|perm> [reason]");
            return true;
        }
        const std::string durationToken = LowerCopy(tokens[2]);
        bool permanent = false;
        std::uint64_t durationSeconds = 0;
        if (durationToken == "perm" || durationToken == "permanent" || durationToken == "0") {
            permanent = true;
        } else {
            std::uint64_t minutes = 0;
            if (!ParseUint64Decimal(durationToken, minutes) || minutes == 0 ||
                minutes > 5256000ULL) { // 10 years max
                handler->SendSysMessage("Duration must be positive minutes (max 5256000) or 'perm'.");
                return true;
            }
            durationSeconds = minutes * 60ULL;
        }
        const std::string reason = SanitizeReason(tokens.size() > 3 ? JoinFrom(tokens, 3) : std::string("voice policy violation"));
        const std::uint64_t nowWall = WallNowMs();
        const std::uint32_t bannedBy = player->GetSession() ? player->GetSession()->GetAccountId() : 0;

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (!m_started || !m_config.enabled) {
                handler->SendSysMessage("Proximity voice is disabled on this server.");
                return true;
            }
            if (!m_router.SetBan(targetAccount, reason, bannedBy, nowWall, durationSeconds, permanent)) {
                handler->SendSysMessage("Unable to apply ban (invalid duration).");
                return true;
            }
            std::vector<std::uint64_t> banGuids;
            for (std::unordered_map<std::uint64_t, TrackedPlayer>::const_iterator itr = m_tracked.begin();
                 itr != m_tracked.end(); ++itr) {
                if (itr->second.accountId == targetAccount || itr->first == targetGuid.GetRawValue()) {
                    banGuids.push_back(itr->first);
                }
            }
            for (std::size_t i = 0; i < banGuids.size(); ++i) {
                RevokeTrackedLocked(banGuids[i], "ban");
            }
            FlushPendingRevokesLocked();
            m_dirty = true;

            if (m_dbPersistenceActive && CharacterDatabase) {
                const std::string escapedReason = EscapeSqlLiteral(reason);
                bool writeOk = true;
                if (permanent) {
                    writeOk = CharacterDatabase.PExecute(
                        "REPLACE INTO `twow_voice_bans` (`account_id`, `reason`, `banned_by`, `expires_at`) "
                        "VALUES (%u, '%s', %u, NULL)",
                        targetAccount, escapedReason.c_str(), bannedBy);
                } else {
                    const std::uint64_t expiresUnix = (nowWall + durationSeconds * 1000ULL) / 1000ULL;
                    writeOk = CharacterDatabase.PExecute(
                        "REPLACE INTO `twow_voice_bans` (`account_id`, `reason`, `banned_by`, `expires_at`) "
                        "VALUES (%u, '%s', %u, FROM_UNIXTIME(" UI64FMTD "))",
                        targetAccount, escapedReason.c_str(), bannedBy,
                        static_cast<std::uint64_t>(expiresUnix));
                }
                if (!writeOk) {
                    sLog.Out(LOG_BASIC, LOG_LVL_ERROR,
                             "[TwowVoice][DB] Failed to enqueue ban write for account %u.",
                             static_cast<unsigned>(targetAccount));
                }
            }
        }
        handler->SendSysMessage("Proximity voice ban applied; active route revoked.");
        return true;
    }

    handler->SendSysMessage("Unknown .voice subcommand. Use .voice help.");
    return true;
}

} // namespace twow_voice

namespace twow_voice {

void RegisterProximityVoiceScripts() {
    new ProximityVoiceWorldScript();
    new ProximityVoicePlayerScript();
    new ProximityVoiceCommandScript();
}

} // namespace twow_voice

// Core module loader (loader name sanitized from "mod-twow-proximity-voice").
void Addmod_twow_proximity_voiceScripts() {
    twow_voice::RegisterProximityVoiceScripts();
}
